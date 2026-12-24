#include "mdns/DirectMdns.h"
#include "I18n.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <mutex>

namespace tv {
namespace {

constexpr ULONG kDnsQueryRequestVersion1 = 1;
constexpr DWORD kDnsRequestPending = 9506;
constexpr DWORD kWaitTimeoutMs = 2000;

using TrIp4Address = DWORD;
struct TrIp6Address {
    DWORD words[4];
};

struct TrDnsServiceInstance {
    LPWSTR pszInstanceName;
    LPWSTR pszHostName;
    TrIp4Address* ip4Address;
    TrIp6Address* ip6Address;
    WORD wPort;
    WORD wPriority;
    WORD wWeight;
    DWORD dwPropertyCount;
    PWSTR* keys;
    PWSTR* values;
    DWORD dwInterfaceIndex;
};

using TrDnsServiceRegisterComplete = VOID(WINAPI*)(
    DWORD Status,
    PVOID pQueryContext,
    TrDnsServiceInstance* pInstance);

struct TrDnsServiceRegisterRequest {
    ULONG Version;
    ULONG InterfaceIndex;
    TrDnsServiceInstance* pServiceInstance;
    TrDnsServiceRegisterComplete pRegisterCompletionCallback;
    PVOID pQueryContext;
    HANDLE hCredentials;
    BOOL unicastEnabled;
};

struct TrDnsServiceCancel {
    PVOID reserved;
};

using FnDnsServiceRegister = DWORD(WINAPI*)(TrDnsServiceRegisterRequest*, TrDnsServiceCancel*);
using FnDnsServiceRegisterCancel = DWORD(WINAPI*)(TrDnsServiceCancel*);
using FnDnsServiceDeRegister = DWORD(WINAPI*)(TrDnsServiceRegisterRequest*, TrDnsServiceCancel*);
using FnDnsServiceFreeInstance = VOID(WINAPI*)(TrDnsServiceInstance*);

std::string trimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::wstring sanitizeLabel(const std::string& raw, const wchar_t* fallback) {
    std::string trimmed = trimAscii(raw);
    if (trimmed.empty()) return fallback;
    std::wstring wide = i18n::toWide(trimmed);
    for (wchar_t& ch : wide) {
        if (ch == L'.' || ch == L'\r' || ch == L'\n') ch = L'-';
    }
    if (wide.size() > 63) wide.resize(63);
    return wide.empty() ? std::wstring(fallback) : wide;
}

std::wstring localHostFqdn() {
    wchar_t buf[256]{};
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (GetComputerNameExW(ComputerNameDnsHostname, buf, &len) && len > 0) {
        return std::wstring(buf, len) + L".local";
    }
    return L"windows-host.local";
}

struct RegistrationData {
    std::wstring instanceName;
    std::wstring hostName;
    std::vector<std::wstring> keyStorage;
    std::vector<std::wstring> valStorage;
    std::vector<PWSTR> keyPtrs;
    std::vector<PWSTR> valPtrs;
    TrIp4Address ip4 = 0;
    bool hasIp4 = false;
    TrDnsServiceInstance instance{};
};

struct CallbackContext {
    HANDLE event = nullptr;
    FnDnsServiceFreeInstance freeFn = nullptr;
    std::shared_ptr<RegistrationData> reg;
    TrDnsServiceCancel cancel{};
    std::atomic<DWORD> status{kDnsRequestPending};
    std::atomic<int> refs{2};

    void release() {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            if (event) CloseHandle(event);
            delete this;
        }
    }
};

VOID WINAPI onDnsServiceComplete(DWORD status, PVOID context, TrDnsServiceInstance* instance) {
    auto* ctx = static_cast<CallbackContext*>(context);
    if (!ctx) return;
    if (instance && ctx->freeFn) {
        ctx->freeFn(instance);
    }
    ctx->status.store(status, std::memory_order_release);
    if (ctx->event) SetEvent(ctx->event);
    ctx->release();
}

} // namespace

std::vector<std::pair<std::string, std::string>> buildDirectMdnsTxtProperties(
    const std::string& displayName,
    const std::string& hostIP,
    uint16_t port,
    const std::string& scheme,
    const std::string& url) {
    std::string name = trimAscii(displayName);
    if (name.empty()) name = "Windows";
    std::string trimmedUrl = trimAscii(url);
    if (!trimmedUrl.empty()) {
        std::vector<std::pair<std::string, std::string>> props;
        props.reserve(3);
        props.emplace_back("name", std::move(name));
        props.emplace_back("os", "Windows");
        props.emplace_back("url", std::move(trimmedUrl));
        return props;
    }
    std::string proto = trimAscii(scheme);
    if (proto.empty()) proto = "http";

    std::vector<std::pair<std::string, std::string>> props;
    props.reserve(5);
    props.emplace_back("name", std::move(name));
    props.emplace_back("os", "Windows");
    std::string ip = trimAscii(hostIP);
    if (!ip.empty()) {
        props.emplace_back("host", std::move(ip));
    }
    props.emplace_back("port", std::to_string(port));
    props.emplace_back("scheme", std::move(proto));
    return props;
}

std::wstring buildDirectMdnsInstanceName(const std::string& displayName) {
    return sanitizeLabel(displayName, L"Windows") + L"._tailremote._tcp.local";
}

struct DirectMdnsAdvertiser::Impl {
    mutable std::mutex mu;
    FnDnsServiceRegister fnRegister = nullptr;
    FnDnsServiceRegisterCancel fnRegisterCancel = nullptr;
    FnDnsServiceDeRegister fnDeRegister = nullptr;
    FnDnsServiceFreeInstance fnFreeInstance = nullptr;
    std::shared_ptr<RegistrationData> active;
    bool advertising = false;
    std::string activeName;
    std::string activeHostIP;
    uint16_t activePort = 0;
    std::string activeScheme;
    std::string activeUrl;

    bool ensureLoadedLocked() {
        if (fnRegister && fnRegisterCancel && fnDeRegister && fnFreeInstance) return true;
        HMODULE mod = GetModuleHandleW(L"dnsapi.dll");
        bool owned = false;
        if (!mod) {
            mod = LoadLibraryW(L"dnsapi.dll");
            owned = (mod != nullptr);
        }
        if (!mod) return false;
        auto regFn = reinterpret_cast<FnDnsServiceRegister>(GetProcAddress(mod, "DnsServiceRegister"));
        auto cancelFn = reinterpret_cast<FnDnsServiceRegisterCancel>(GetProcAddress(mod, "DnsServiceRegisterCancel"));
        auto deregFn = reinterpret_cast<FnDnsServiceDeRegister>(GetProcAddress(mod, "DnsServiceDeRegister"));
        auto freeFn = reinterpret_cast<FnDnsServiceFreeInstance>(GetProcAddress(mod, "DnsServiceFreeInstance"));
        if (!regFn || !cancelFn || !deregFn || !freeFn) {
            if (owned) FreeLibrary(mod);
            return false;
        }
        fnRegister = regFn;
        fnRegisterCancel = cancelFn;
        fnDeRegister = deregFn;
        fnFreeInstance = freeFn;
        return true;
    }

    void deregisterRegLocked(std::shared_ptr<RegistrationData> reg) {
        if (!reg || !fnDeRegister) return;
        auto* ctx = new CallbackContext();
        ctx->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ctx->freeFn = fnFreeInstance;
        ctx->reg = reg;

        TrDnsServiceRegisterRequest req{};
        req.Version = kDnsQueryRequestVersion1;
        req.InterfaceIndex = 0;
        req.pServiceInstance = &reg->instance;
        req.pRegisterCompletionCallback = onDnsServiceComplete;
        req.pQueryContext = ctx;
        req.hCredentials = nullptr;
        req.unicastEnabled = FALSE;

        DWORD rc = fnDeRegister(&req, nullptr);
        if (rc == kDnsRequestPending) {
            if (ctx->event) WaitForSingleObject(ctx->event, kWaitTimeoutMs);
            ctx->release();
        } else {
            ctx->release();
            ctx->release();
        }
    }

    void deregisterLocked() {
        auto reg = std::move(active);
        advertising = false;
        activeName.clear();
        activeHostIP.clear();
        activePort = 0;
        activeScheme.clear();
        activeUrl.clear();
        deregisterRegLocked(std::move(reg));
    }

    ~Impl() {
        std::lock_guard lock(mu);
        deregisterLocked();
    }
};

DirectMdnsAdvertiser::DirectMdnsAdvertiser() : impl_(std::make_unique<Impl>()) {}
DirectMdnsAdvertiser::~DirectMdnsAdvertiser() = default;

bool DirectMdnsAdvertiser::start(const std::string& displayName,
                                 const std::string& hostIP,
                                 uint16_t port,
                                 const std::string& scheme,
                                 const std::string& url) {
    if (port == 0) return false;
    std::string trimmedName = trimAscii(displayName);
    std::string trimmedUrl = trimAscii(url);
    std::string trimmedIP = trimmedUrl.empty() ? trimAscii(hostIP) : std::string{};
    std::string trimmedScheme = trimmedUrl.empty() ? trimAscii(scheme) : std::string{};

    std::lock_guard lock(impl_->mu);
    if (impl_->advertising &&
        impl_->activeName == trimmedName &&
        impl_->activeHostIP == trimmedIP &&
        impl_->activePort == port &&
        impl_->activeScheme == trimmedScheme &&
        impl_->activeUrl == trimmedUrl) {
        return true;
    }
    impl_->deregisterLocked();
    if (!impl_->ensureLoadedLocked()) return false;

    auto reg = std::make_shared<RegistrationData>();
    reg->instanceName = buildDirectMdnsInstanceName(displayName);
    reg->hostName = localHostFqdn();

    auto props = buildDirectMdnsTxtProperties(displayName, trimmedIP, port, trimmedScheme, trimmedUrl);
    reg->keyStorage.reserve(props.size());
    reg->valStorage.reserve(props.size());
    reg->keyPtrs.reserve(props.size());
    reg->valPtrs.reserve(props.size());
    for (const auto& [k, v] : props) {
        reg->keyStorage.push_back(i18n::toWide(k));
        reg->valStorage.push_back(i18n::toWide(v));
    }
    for (size_t i = 0; i < props.size(); ++i) {
        reg->keyPtrs.push_back(reg->keyStorage[i].data());
        reg->valPtrs.push_back(reg->valStorage[i].data());
    }

    if (!trimmedIP.empty()) {
        in_addr addr{};
        if (InetPtonA(AF_INET, trimmedIP.c_str(), &addr) == 1) {
            reg->ip4 = addr.S_un.S_addr;
            reg->hasIp4 = true;
        }
    }

    reg->instance.pszInstanceName = reg->instanceName.data();
    reg->instance.pszHostName = reg->hostName.data();
    reg->instance.ip4Address = reg->hasIp4 ? &reg->ip4 : nullptr;
    reg->instance.ip6Address = nullptr;
    reg->instance.wPort = port;
    reg->instance.wPriority = 0;
    reg->instance.wWeight = 0;
    reg->instance.dwPropertyCount = static_cast<DWORD>(props.size());
    reg->instance.keys = reg->keyPtrs.data();
    reg->instance.values = reg->valPtrs.data();
    reg->instance.dwInterfaceIndex = 0;

    auto* ctx = new CallbackContext();
    ctx->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ctx->freeFn = impl_->fnFreeInstance;
    ctx->reg = reg;

    TrDnsServiceRegisterRequest req{};
    req.Version = kDnsQueryRequestVersion1;
    req.InterfaceIndex = 0;
    req.pServiceInstance = &reg->instance;
    req.pRegisterCompletionCallback = onDnsServiceComplete;
    req.pQueryContext = ctx;
    req.hCredentials = nullptr;
    req.unicastEnabled = FALSE;

    DWORD rc = impl_->fnRegister(&req, &ctx->cancel);
    if (rc == kDnsRequestPending) {
        DWORD waitRc = ctx->event ? WaitForSingleObject(ctx->event, kWaitTimeoutMs) : WAIT_FAILED;
        if (waitRc == WAIT_OBJECT_0) {
            DWORD cbStatus = ctx->status.load(std::memory_order_acquire);
            ctx->release();
            if (cbStatus != ERROR_SUCCESS) return false;
            impl_->active = std::move(reg);
            impl_->advertising = true;
            impl_->activeName = std::move(trimmedName);
            impl_->activeHostIP = std::move(trimmedIP);
            impl_->activePort = port;
            impl_->activeScheme = std::move(trimmedScheme);
            impl_->activeUrl = std::move(trimmedUrl);
            return true;
        }
        if (impl_->fnRegisterCancel) {
            impl_->fnRegisterCancel(&ctx->cancel);
        }
        if (ctx->event && WaitForSingleObject(ctx->event, kWaitTimeoutMs) == WAIT_OBJECT_0) {
            DWORD cbStatus = ctx->status.load(std::memory_order_acquire);
            ctx->release();
            if (cbStatus == ERROR_SUCCESS) {
                impl_->deregisterRegLocked(std::move(reg));
            }
            return false;
        }
        ctx->release();
        return false;
    }

    ctx->release();
    ctx->release();
    if (rc == ERROR_SUCCESS) {
        impl_->active = std::move(reg);
        impl_->advertising = true;
        impl_->activeName = std::move(trimmedName);
        impl_->activeHostIP = std::move(trimmedIP);
        impl_->activePort = port;
        impl_->activeScheme = std::move(trimmedScheme);
        impl_->activeUrl = std::move(trimmedUrl);
        return true;
    }
    return false;
}

void DirectMdnsAdvertiser::stop() {
    std::lock_guard lock(impl_->mu);
    impl_->deregisterLocked();
}

bool DirectMdnsAdvertiser::isAdvertising() const {
    std::lock_guard lock(impl_->mu);
    return impl_->advertising;
}

} // namespace tv
