#include "WgcTrayBridge.h"
#include "GraphicsCapture.h"
#include "TimerResolution.h"

#include <d3d10.h>
#include <d3d11_1.h>
#include <roapi.h>
#include <sddl.h>
#include <algorithm>
#include <chrono>
#include <iterator>
#include <memory>
#include <thread>
#include <vector>

namespace tv {
namespace {
constexpr DWORD attached = 2; // Client opened both named objects.
constexpr DWORD protocol = 0x32434757; // WGC2
enum class Status : DWORD { Starting, Ready, Unsupported, Recreate, Failed };
struct StartRequest {
    DWORD version = protocol;
    LUID adapter{};
    UINT width{}, height{};
    DWORD cursor{};
    DWORD hdr{};
    wchar_t display[CCHDEVICENAME]{};
};
struct Reply {
    Status status = Status::Unsupported;
    GUID resources{};
};
static_assert(sizeof(StartRequest) == 92 && sizeof(Reply) == 20);

class ScopedHandle {
    HANDLE h_ = nullptr;
public:
    ScopedHandle() = default;
    explicit ScopedHandle(HANDLE h) noexcept : h_(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    ~ScopedHandle() { reset(); }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    ScopedHandle(ScopedHandle&& o) noexcept : h_(o.h_) { o.h_ = nullptr; }
    ScopedHandle& operator=(ScopedHandle&& o) noexcept {
        if (this != &o) { reset(); h_ = o.h_; o.h_ = nullptr; }
        return *this;
    }
    void reset(HANDLE h = nullptr) noexcept {
        if (h_) CloseHandle(h_);
        h_ = (h == INVALID_HANDLE_VALUE) ? nullptr : h;
    }
    HANDLE get() const noexcept { return h_; }
    HANDLE* put() noexcept { reset(); return &h_; }
    explicit operator bool() const noexcept { return h_ != nullptr; }
};

struct ScopedRoInit {
    bool ok = false;
    ScopedRoInit() noexcept : ok(SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED))) {}
    ~ScopedRoInit() { if (ok) RoUninitialize(); }
    ScopedRoInit(const ScopedRoInit&) = delete;
    ScopedRoInit& operator=(const ScopedRoInit&) = delete;
};

struct Security {
    PSECURITY_DESCRIPTOR descriptor{};
    SECURITY_ATTRIBUTES attributes{sizeof(attributes)};
    bool init() {
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:P(A;;GA;;;SY)(A;;GA;;;OW)", SDDL_REVISION_1, &descriptor, nullptr)) {
            return false;
        }
        attributes.lpSecurityDescriptor = descriptor;
        return true;
    }
    ~Security() { if (descriptor) LocalFree(descriptor); }
};

bool pipeName(std::wstring& out) {
    DWORD session{};
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return false;
    out = L"\\\\.\\pipe\\TailRemote.WgcBridge." + std::to_wstring(session);
    return true;
}

bool resourceName(const GUID& id, std::wstring& out) {
    wchar_t guid[40]{};
    if (!StringFromGUID2(id, guid, static_cast<int>(std::size(guid)))) return false;
    out = std::wstring(L"Local\\TailRemote.WgcBridge.") + guid;
    return true;
}

bool isLocalTray(HANDLE pipe, uint32_t* pidOut = nullptr) {
    if (pidOut) *pidOut = 0;
    ULONG pid{}, session{};
    DWORD ownSession{};
    if (!GetNamedPipeServerProcessId(pipe, &pid) || pid == 0 ||
        !GetNamedPipeServerSessionId(pipe, &session) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &ownSession) || session != ownSession) return false;
    ScopedHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) return false;
    wchar_t peer[32768], own[32768];
    DWORD peerSize = static_cast<DWORD>(std::size(peer)), ownSize = static_cast<DWORD>(std::size(own));
    if (!QueryFullProcessImageNameW(process.get(), 0, peer, &peerSize) ||
        !QueryFullProcessImageNameW(GetCurrentProcess(), 0, own, &ownSize) ||
        _wcsicmp(peer, own) != 0) return false;
    if (pidOut) *pidOut = static_cast<uint32_t>(pid);
    return true;
}

ScopedHandle openVerifiedTrayPipe(uint32_t* pidOut = nullptr) {
    if (pidOut) *pidOut = 0;
    std::wstring pName;
    if (!pipeName(pName)) return {};
    ScopedHandle pipe(CreateFileW(pName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    if (!pipe || !isLocalTray(pipe.get(), pidOut)) return {};
    return pipe;
}

enum class IO { Received, Empty, Closed };
template<typename T> IO receive(HANDLE pipe, T& message) {
    DWORD bytes{};
    OVERLAPPED io{};
    if (ReadFile(pipe, &message, sizeof(message), &bytes, &io) ||
        (GetLastError() == ERROR_IO_PENDING && GetOverlappedResult(pipe, &io, &bytes, TRUE)))
        return bytes == sizeof(message) ? IO::Received : IO::Closed;
    return GetLastError() == ERROR_NO_DATA ? IO::Empty : IO::Closed;
}

template<typename T> bool send(HANDLE pipe, const T& message) {
    DWORD bytes{};
    OVERLAPPED io{};
    return (WriteFile(pipe, &message, sizeof(message), &bytes, &io) ||
        (GetLastError() == ERROR_IO_PENDING && GetOverlappedResult(pipe, &io, &bytes, TRUE))) && bytes == sizeof(message);
}

struct Target {
    ComPtr<IDXGIAdapter1> adapter;
    HMONITOR monitor{};
};

bool findTarget(const StartRequest& request, Target& out) {
    for (auto& display : displays()) {
        if (_wcsicmp(display.name.c_str(), request.display) != 0) continue;
        DXGI_ADAPTER_DESC1 adapter{};
        if (!display.adapter || FAILED(display.adapter->GetDesc1(&adapter))) return false;
        if (adapter.AdapterLuid.HighPart != request.adapter.HighPart || adapter.AdapterLuid.LowPart != request.adapter.LowPart)
            continue;
        HMONITOR monitor = display.monitor;
        if (!monitor && display.output) {
            DXGI_OUTPUT_DESC output{};
            if (SUCCEEDED(display.output->GetDesc(&output))) monitor = output.Monitor;
        }
        if (!monitor) return false;
        out = {display.adapter, monitor};
        return true;
    }
    return false;
}

bool serveCapture(HANDLE pipe, const StartRequest& request, Security& security, const std::atomic_bool& quitting,
                  bool& unsupportedOut) {
    unsupportedOut = false;
    Target target;
    if (!findTarget(request, target)) return false;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(target.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)))
        return false;
    ComPtr<ID3D10Multithread> protection;
    if (FAILED(context.As(&protection))) return false;
    protection->SetMultithreadProtected(TRUE);
    const bool hdr = request.hdr != 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = request.width;
    desc.Height = request.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) return false;
    D3D11_TEXTURE2D_DESC latestDesc = desc;
    latestDesc.BindFlags = 0;
    latestDesc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> latest;
    if (FAILED(device->CreateTexture2D(&latestDesc, nullptr, &latest))) return false;
    ComPtr<IDXGIResource1> resource;
    ComPtr<IDXGIKeyedMutex> mutex;
    if (FAILED(texture.As(&resource)) || FAILED(texture.As(&mutex))) return false;

    Reply reply{Status::Ready};
    if (FAILED(CoCreateGuid(&reply.resources))) return false;
    std::wstring name;
    if (!resourceName(reply.resources, name)) return false;
    ScopedHandle shared;
    if (FAILED(resource->CreateSharedHandle(&security.attributes,
            DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, name.c_str(), shared.put())))
        return false;
    ScopedHandle event(CreateEventW(&security.attributes, FALSE, FALSE, (name + L".Frame").c_str()));
    if (!event) return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) return true;
    auto capture = GraphicsCapture::create(target.monitor, device.Get(), nullptr, request.cursor != 0, true,
                                           nullptr, &unsupportedOut, hdr);
    if (!capture) return false;
    if (!send(pipe, reply)) return true;
    ScopedTimerResolution timerResolution(1);

    auto tryPublish = [&](ID3D11Texture2D* src, DWORD waitMs, bool& failedOut) -> bool {
        HRESULT acquired = mutex->AcquireSync(1, 0);
        if (acquired == WAIT_TIMEOUT) acquired = mutex->AcquireSync(0, waitMs);
        if (acquired == WAIT_TIMEOUT) return false;
        if (acquired != S_OK) { failedOut = true; return false; }
        context->CopyResource(texture.Get(), src);
        context->Flush();
        if (FAILED(mutex->ReleaseSync(1)) || !SetEvent(event.get())) {
            failedOut = true;
            return false;
        }
        return true;
    };

    auto attachDeadline = GetTickCount64() + 1000;
    bool clientReady = false;
    bool hasPending = false;
    while (!quitting) {
        DWORD cursor{};
        auto control = receive(pipe, cursor);
        if (control == IO::Closed) return true;
        if (!clientReady) {
            if (control == IO::Received && cursor == attached) clientReady = true;
            else if (control == IO::Received || GetTickCount64() >= attachDeadline) return true;
            else Sleep(1);
            continue;
        }
        if (control == IO::Received) {
            if (cursor > 1) return true;
            capture->setCursor(cursor != 0);
        }
        bool resized = false;
        bool failed = false;
        bool readErr = false;
        capture->read(hasPending ? 1 : 8, [&](ID3D11Texture2D* frame, auto size) {
            D3D11_TEXTURE2D_DESC actual{};
            frame->GetDesc(&actual);
            resized = UINT(size.Width) != desc.Width || UINT(size.Height) != desc.Height ||
                actual.Width != desc.Width || actual.Height != desc.Height ||
                actual.Format != desc.Format;
            if (resized) return;
            if (tryPublish(frame, 0, failed)) {
                hasPending = false;
            } else if (!failed) {
                context->CopyResource(latest.Get(), frame);
                hasPending = true;
            }
        }, &readErr);
        if (!failed && !readErr && !resized && hasPending) {
            if (tryPublish(latest.Get(), 1, failed)) {
                hasPending = false;
            }
        }
        if (failed || readErr) return false;
        if (resized) {
            if (send(pipe, Reply{Status::Recreate})) SetEvent(event.get());
            return true;
        }
    }
    return true;
}

void servePipe(HANDLE pipe, Security& security, const std::atomic_bool& quitting) {
    StartRequest request{};
    auto deadline = GetTickCount64() + 1000;
    while (!quitting && GetTickCount64() < deadline) {
        auto status = receive(pipe, request);
        if (status == IO::Closed) return;
        if (status == IO::Empty) { Sleep(2); continue; }
        if (request.version != protocol || !request.width || !request.height ||
            request.width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            request.height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            request.display[CCHDEVICENAME - 1] != 0 || request.cursor > 1 || request.hdr > 1) return;
        if (!send(pipe, Reply{Status::Starting})) return;
        bool unsupported = false;
        if (!serveCapture(pipe, request, security, quitting, unsupported)) {
            send(pipe, Reply{unsupported ? Status::Unsupported : Status::Failed});
        }
        return;
    }
}
} // namespace

void runWgcTrayBridgeServer(const std::atomic_bool& quitting) {
    ScopedRoInit roInit;
    Security security;
    std::wstring name;
    if (!security.init() || !pipeName(name)) {
        OutputDebugStringW(L"TailRemote WGC tray bridge unavailable\n");
        return;
    }
    constexpr DWORD kMaxBridgeClients = 8;
    struct Worker {
        std::atomic_bool done{false};
        std::jthread thread;
    };
    std::vector<std::unique_ptr<Worker>> workers;
    auto reapWorkers = [&]() {
        workers.erase(
            std::remove_if(workers.begin(), workers.end(),
                [](const std::unique_ptr<Worker>& w) { return w->done.load(std::memory_order_acquire); }),
            workers.end());
    };
    auto createInstance = [&](bool first) {
        DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
            (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
        return ScopedHandle(CreateNamedPipeW(name.c_str(), openMode,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS,
            kMaxBridgeClients, 4096, 4096, 0, &security.attributes));
    };

    ScopedHandle pipe = createInstance(true);
    if (!pipe) return;
    while (!quitting) {
        reapWorkers();
        if (!pipe) {
            if (workers.size() >= kMaxBridgeClients) {
                Sleep(50);
                continue;
            }
            pipe = createInstance(false);
            if (!pipe) {
                Sleep(50);
                continue;
            }
        }
        OVERLAPPED accept{};
        DWORD bytes{};
        if (!ConnectNamedPipe(pipe.get(), &accept)) {
            auto error = GetLastError();
            if (error == ERROR_IO_PENDING) {
                while (!quitting && WaitForSingleObject(pipe.get(), 100) == WAIT_TIMEOUT) {
                    reapWorkers();
                }
                if (quitting) CancelIoEx(pipe.get(), &accept);
                if (!GetOverlappedResult(pipe.get(), &accept, &bytes, TRUE)) {
                    DisconnectNamedPipe(pipe.get());
                    continue;
                }
            } else if (error != ERROR_PIPE_CONNECTED) {
                if (error != ERROR_NO_DATA) break;
                DisconnectNamedPipe(pipe.get());
                continue;
            }
        }
        auto clientPipe = std::move(pipe);
        workers.push_back(std::make_unique<Worker>());
        Worker* raw = workers.back().get();
        raw->thread = std::jthread([p = std::move(clientPipe), &security, &quitting, raw]() mutable {
            ScopedRoInit workerRoInit;
            DWORD mode = PIPE_READMODE_MESSAGE | PIPE_NOWAIT;
            if (SetNamedPipeHandleState(p.get(), &mode, nullptr, nullptr)) {
                servePipe(p.get(), security, quitting);
                // Wait briefly for the client to read and close the pipe.
                auto end = GetTickCount64() + 1000;
                while (!quitting && GetTickCount64() < end &&
                    PeekNamedPipe(p.get(), nullptr, 0, nullptr, nullptr, nullptr)) Sleep(2);
            }
            DisconnectNamedPipe(p.get());
            raw->done.store(true, std::memory_order_release);
        });
    }
}

struct WgcBridgeClient::State {
    ScopedHandle pipe;
    ScopedHandle event;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    bool cursor{};
};
WgcBridgeClient::WgcBridgeClient(std::unique_ptr<State> state) : state_(std::move(state)) {}
WgcBridgeClient::~WgcBridgeClient() = default;

uint32_t WgcBridgeClient::probeServerPid() {
    uint32_t pid = 0;
    return openVerifiedTrayPipe(&pid) ? pid : 0u;
}

std::unique_ptr<WgcBridgeClient> WgcBridgeClient::connect(ID3D11Device* device, LUID adapter,
    const std::wstring& displayName, UINT width, UINT height, bool showCursor, bool hdr,
    BridgeConnectStatus* statusOut) {
    if (statusOut) *statusOut = BridgeConnectStatus::Transient;
    auto state = std::make_unique<State>();
    state->pipe = openVerifiedTrayPipe();
    if (!state->pipe) return {};
    DWORD mode = PIPE_READMODE_MESSAGE | PIPE_NOWAIT;
    if (!SetNamedPipeHandleState(state->pipe.get(), &mode, nullptr, nullptr)) return {};
    StartRequest start{};
    start.adapter = adapter;
    start.width = width;
    start.height = height;
    start.cursor = showCursor;
    start.hdr = hdr ? 1u : 0u;
    if (displayName.size() >= std::size(start.display)) return {};
    std::copy(displayName.begin(), displayName.end(), start.display);
    if (!send(state->pipe.get(), start)) return {};
    Reply reply{};
    auto deadline = GetTickCount64() + 150;
    bool starting = false;
    for (;;) {
        auto status = receive(state->pipe.get(), reply);
        if (status == IO::Received) {
            if (reply.status != Status::Starting || starting) break;
            starting = true;
            // Extend deadline once startup is acknowledged.
            deadline = GetTickCount64() + 2000;
        }
        if (status == IO::Closed || GetTickCount64() >= deadline) return {};
        Sleep(1);
    }
    if (reply.status == Status::Unsupported) {
        if (statusOut) *statusOut = BridgeConnectStatus::Unsupported;
        return {};
    }
    if (reply.status != Status::Ready) return {};
    std::wstring name;
    if (!resourceName(reply.resources, name)) return {};
    ComPtr<ID3D11Device1> device1;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device1)))) return {};
    if (FAILED(device1->OpenSharedResourceByName(name.c_str(),
        DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, IID_PPV_ARGS(&state->texture)))) return {};
    D3D11_TEXTURE2D_DESC desc{};
    state->texture->GetDesc(&desc);
    const DXGI_FORMAT expectedFormat = hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (desc.Width != width || desc.Height != height || desc.Format != expectedFormat) return {};
    if (FAILED(state->texture.As(&state->mutex))) return {};
    state->event.reset(OpenEventW(SYNCHRONIZE, FALSE, (name + L".Frame").c_str()));
    if (!state->event || !send(state->pipe.get(), attached)) return {};
    state->cursor = showCursor;
    if (statusOut) *statusOut = BridgeConnectStatus::Connected;
    return std::unique_ptr<WgcBridgeClient>(new WgcBridgeClient(std::move(state)));
}

BridgeResult WgcBridgeClient::read(unsigned timeout, bool showCursor,
    const std::function<bool(ID3D11Texture2D*)>& convert) {
    auto& state = *state_;
    bool update = state.cursor != showCursor;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
    for (;;) {
        Reply reply{};
        auto status = receive(state.pipe.get(), reply);
        if (status == IO::Closed) return BridgeResult::Disconnected;
        if (status == IO::Received) return reply.status == Status::Recreate ? BridgeResult::Recreate : BridgeResult::Disconnected;
        if (update) {
            if (!send(state.pipe.get(), DWORD(showCursor))) return BridgeResult::Disconnected;
            state.cursor = showCursor;
            update = false;
        }
        const auto now = std::chrono::steady_clock::now();
        DWORD wait = 0;
        if (now < deadline) {
            const auto remMs = std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count();
            wait = static_cast<DWORD>(std::min<long long>(remMs, 10));
        }
        auto signaled = WaitForSingleObject(state.event.get(), wait);
        if (signaled == WAIT_OBJECT_0) {
            auto acquired = state.mutex->AcquireSync(1, 0);
            if (acquired == S_OK) {
                const bool converted = convert(state.texture.Get());
                const HRESULT rel = state.mutex->ReleaseSync(0);
                return (converted && rel == S_OK) ? BridgeResult::Frame : BridgeResult::Disconnected;
            }
            if (acquired != WAIT_TIMEOUT) return BridgeResult::Disconnected;
        } else if (signaled != WAIT_TIMEOUT) return BridgeResult::Disconnected;
        if (std::chrono::steady_clock::now() >= deadline) return BridgeResult::Timeout;
    }
}
} // namespace tv
