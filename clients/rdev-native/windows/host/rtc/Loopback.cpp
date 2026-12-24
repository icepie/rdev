#include "Loopback.h"
#include "media/Desktop.h"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include "TailOpus.h"
#include "tailrtc.h"
#include <atomic>
#include <cstdio>
#include <new>
#include <vector>

namespace tv {
namespace {
class DefaultRenderWatcher final : public IMMNotificationClient {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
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
        const ULONG n = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0) delete this;
        return n;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole) {
            changed_.store(true, std::memory_order_release);
        }
        return S_OK;
    }

    bool changed() const { return changed_.load(std::memory_order_acquire); }
    void consumeChange() { changed_.exchange(false, std::memory_order_acq_rel); }

private:
    std::atomic<ULONG> refs_{1};
    std::atomic_bool changed_{false};
};
} // namespace

bool Loopback::start(PacketCallback onPacket) {
    if (running_.load(std::memory_order_relaxed)) return true;
    HANDLE readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!readyEvent) return false;
    struct EventGuard {
        HANDLE h;
        ~EventGuard() { if (h) CloseHandle(h); }
    } eventGuard{readyEvent};
    bool readyOk = false;
    thread_ = std::jthread([this, onPacket = std::move(onPacket), readyEvent, &readyOk](std::stop_token stop) mutable {
        auto init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool signaled = false;
        auto signalReady = [&](bool ok) {
            if (!signaled) {
                readyOk = ok;
                signaled = true;
                SetEvent(readyEvent);
            }
        };
        auto checkAudio = [&](HRESULT hr, const char* op) -> bool {
            if (SUCCEEDED(hr)) return true;
            std::fprintf(stderr, "WASAPI: %s\n", formatHr(hr, op).c_str());
            return false;
        };
        TailOpusEncoder* encoder = tailopus_create(48000, 2, 128000);
        if (!encoder) {
            std::fprintf(stderr, "WASAPI: Opus CELT encoder initialization failed\n");
        } else {
            WAVEFORMATEX fmt{WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
            constexpr size_t kFrameSamples = 960; // 20 ms at 48 kHz
            constexpr size_t kFrameInts = kFrameSamples * 2; // stereo
            std::vector<int16_t> pending;
            pending.reserve(kFrameInts * 4);
            uint8_t opusBuf[TAILRTC_AUDIO_MAX_PAYLOAD];
            LARGE_INTEGER qpcFreq{};
            QueryPerformanceFrequency(&qpcFreq);
            const uint64_t freq = (qpcFreq.QuadPart > 0) ? static_cast<uint64_t>(qpcFreq.QuadPart) : 10000000ULL;
            auto wallRtpTs48k = [freq]() -> uint32_t {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                const uint64_t c = static_cast<uint64_t>(now.QuadPart);
                return static_cast<uint32_t>((c / freq) * 48000ULL + ((c % freq) * 48000ULL) / freq);
            };
            bool hasTs = false;
            uint32_t rtpTs48k = 0;

            running_.store(true, std::memory_order_release);

            {
                ComPtr<IMMDeviceEnumerator> endpoints;
                ComPtr<DefaultRenderWatcher> watcher;
                bool watcherRegistered = false;
                auto resetMonitor = [&]() {
                    if (watcherRegistered && endpoints && watcher) {
                        endpoints->UnregisterEndpointNotificationCallback(watcher.Get());
                        watcherRegistered = false;
                    }
                    watcher.Reset();
                    endpoints.Reset();
                };
                struct MonitorGuard {
                    decltype(resetMonitor)& reset;
                    ~MonitorGuard() { reset(); }
                } monitorGuard{resetMonitor};

                while (!stop.stop_requested()) {
                    bool switched = false;
                    HRESULT lastHr = S_OK;
                    auto trackAudio = [&](HRESULT hr, const char* op) -> bool {
                        lastHr = hr;
                        return checkAudio(hr, op);
                    };

                    if (!endpoints) {
                        if (trackAudio(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&endpoints)), "Audio endpoints")) {
                            watcher.Attach(new (std::nothrow) DefaultRenderWatcher());
                            if (watcher && checkAudio(endpoints->RegisterEndpointNotificationCallback(watcher.Get()), "Register audio device watcher")) {
                                watcherRegistered = true;
                            }
                        }
                    }

                    if (endpoints) {
                        ComPtr<IMMDevice> speaker;
                        ComPtr<IAudioClient> audio;
                        ComPtr<IAudioCaptureClient> capture;

                        if (watcher) watcher->consumeChange();
                        if (trackAudio(endpoints->GetDefaultAudioEndpoint(eRender, eConsole, &speaker), "Default speaker") &&
                            trackAudio(speaker->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)audio.GetAddressOf()), "Activate loopback") &&
                            trackAudio(audio->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK |
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                200000, 0, &fmt, nullptr), "Initialize system audio") &&
                            trackAudio(audio->GetService(IID_PPV_ARGS(&capture)), "Loopback capture service") &&
                            trackAudio(audio->Start(), "Start system audio")) {
                            signalReady(true);
                            pending.clear();

                            while (!stop.stop_requested()) {
                                if (watcher && watcher->changed()) {
                                    switched = true;
                                    break;
                                }
                                UINT32 size = 0;
                                if (!trackAudio(capture->GetNextPacketSize(&size), "Read audio endpoint")) break;
                                if (!size) { Sleep(3); continue; }
                                BYTE* data = nullptr;
                                DWORD flags = 0;
                                if (!trackAudio(capture->GetBuffer(&data, &size, &flags, nullptr, nullptr), "Read system audio")) break;
                                const size_t samples = size_t(size) * 2;
                                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                                    pending.insert(pending.end(), samples, 0);
                                } else {
                                    pending.insert(pending.end(), reinterpret_cast<const int16_t*>(data),
                                                   reinterpret_cast<const int16_t*>(data) + samples);
                                }
                                capture->ReleaseBuffer(size);

                                size_t used = 0;
                                while (pending.size() - used >= kFrameInts) {
                                    const uint32_t wallTs = wallRtpTs48k();
                                    if (!hasTs) {
                                        rtpTs48k = wallTs;
                                        hasTs = true;
                                    } else {
                                        const int32_t drift = static_cast<int32_t>(wallTs - rtpTs48k);
                                        /* Re-sync forward on capture gaps (> 200 ms) while keeping steady 960-tick steps normally */
                                        if (drift > 9600) rtpTs48k = wallTs;
                                    }
                                    int encoded = tailopus_encode_i16(encoder, pending.data() + used, int(kFrameSamples),
                                                                      opusBuf, int(sizeof(opusBuf)));
                                    if (encoded > 0 && onPacket) {
                                        onPacket(opusBuf, static_cast<size_t>(encoded), rtpTs48k);
                                    }
                                    rtpTs48k += static_cast<uint32_t>(kFrameSamples);
                                    used += kFrameInts;
                                }
                                if (used > 0) {
                                    pending.erase(pending.begin(), pending.begin() + used);
                                }
                            }
                            audio->Stop();
                            pending.clear();
                        } else {
                            signalReady(true);
                        }
                    } else {
                        signalReady(true);
                    }

                    if (lastHr == AUDCLNT_E_SERVICE_NOT_RUNNING || HRESULT_FACILITY(lastHr) == FACILITY_RPC) {
                        resetMonitor();
                    }

                    if (switched) continue;
                    for (int i = 0; i < 10 && !stop.stop_requested(); ++i) {
                        if (i >= 1 && watcher && watcher->changed()) break;
                        Sleep(50);
                    }
                }
            }
        }
        signalReady(false);
        if (encoder) tailopus_destroy(encoder);
        running_.store(false, std::memory_order_release);
        if (SUCCEEDED(init)) CoUninitialize();
    });
    WaitForSingleObject(readyEvent, INFINITE);
    return readyOk;
}

void Loopback::stop() {
    if (thread_.joinable()) {
        thread_.request_stop();
        thread_.join();
    }
    running_.store(false, std::memory_order_release);
}
} // namespace tv
