#include "DirectNetwork.h"
#include "mdns/DirectMdns.h"
#include "SettingsStore.h"
#include "WinFs.h"
#include <winsock2.h>
#include <windns.h>
#include <aclapi.h>
#include <sddl.h>
#include <atomic>
#include <cstdio>
#include <string>

using namespace tv;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

int main() {
    // 1. Excluded IPv4 ranges (loopback, link-local, RFC 2544 benchmark/proxy TUN 198.18.0.0/15)
    CHECK(isExcludedDirectIPv4("127.0.0.1"));
    CHECK(isExcludedDirectIPv4("169.254.1.2"));
    CHECK(isExcludedDirectIPv4("198.18.0.1"));
    CHECK(isExcludedDirectIPv4("198.19.255.254"));

    CHECK(!isExcludedDirectIPv4("198.17.255.254"));
    CHECK(!isExcludedDirectIPv4("198.20.0.1"));
    CHECK(!isExcludedDirectIPv4("198.180.1.1"));
    CHECK(!isExcludedDirectIPv4("192.168.1.10"));
    CHECK(!isExcludedDirectIPv4("100.64.0.1"));

    // 2. Link-local IPv4 host resolution (RFC 3927 169.254.0.0/16)
    CHECK(isLinkLocalDirectIPv4("169.254.1.2"));
    CHECK(!isLinkLocalDirectIPv4("192.168.1.2"));

    DirectInterface wlan{"WLAN", "192.168.1.20", "LAN \xC2\xB7 192.168.1.20"};
    DirectInterface llEth{"Ethernet", "169.254.10.20", "Ethernet \xC2\xB7 169.254.10.20"};
    DirectInterface llAlt{"Ethernet 2", "169.254.88.5", "Ethernet 2 \xC2\xB7 169.254.88.5"};
    const std::vector<DirectInterface> active{wlan};
    const std::vector<DirectInterface> emptyActive{};
    const std::vector<DirectInterface> linkLocal{llEth, llAlt};
    const std::vector<DirectInterface> emptyLinkLocal{};

    // Explicit local 169.254.x.x Host header matches active local link-local interface
    CHECK(resolveDirectHostIP("169.254.10.20:7444", "169.254.42.9", active, linkLocal) == "169.254.10.20");
    CHECK(resolveDirectHostIP("[::ffff:169.254.10.20]:7444", "::ffff:169.254.42.9", active, linkLocal) == "169.254.10.20");
    CHECK(resolveDirectHostIP("169.254.88.5:7444", "169.254.42.9", active, linkLocal) == "169.254.88.5");
    CHECK(resolveDirectHostIP("169.254.10.20:7444", "169.254.42.9", emptyActive, linkLocal) == "169.254.10.20");

    // Link-local peer with non-IP Host header resolves to local link-local interface (/24 preferred, then /16)
    CHECK(resolveDirectHostIP("host.local:7444", "169.254.88.99", active, linkLocal) == "169.254.88.5");
    CHECK(resolveDirectHostIP("host.local:7444", "::ffff:169.254.88.99", active, linkLocal) == "169.254.88.5");
    CHECK(resolveDirectHostIP("host.local:7444", "169.254.42.9", active, linkLocal) == "169.254.10.20");
    CHECK(resolveDirectHostIP("host.local:7444", "169.254.42.9", emptyActive, linkLocal) == "169.254.10.20");

    // Spoofed/non-local 169.254.x.x Host header is rejected
    CHECK(resolveDirectHostIP("169.254.99.99:7444", "192.168.1.55", active, linkLocal) == "192.168.1.20");
    CHECK(resolveDirectHostIP("169.254.99.99:7444", "192.168.1.55", emptyActive, linkLocal).empty());
    CHECK(resolveDirectHostIP("169.254.10.20:7444", "192.168.1.55", active, emptyLinkLocal) == "192.168.1.20");

    // Normal non-link-local requests never fall back to link-local interfaces
    CHECK(resolveDirectHostIP("192.168.1.20:7444", "192.168.1.55", active, linkLocal) == "192.168.1.20");
    CHECK(resolveDirectHostIP("host.local:7444", "192.168.1.55", emptyActive, linkLocal).empty());

    // 3. Per-boot local management key persistence & safe removal
    {
        wchar_t tempRoot[MAX_PATH]{};
        DWORD n = GetTempPathW(ARRAYSIZE(tempRoot), tempRoot);
        CHECK(n > 0 && n < ARRAYSIZE(tempRoot));
        const std::wstring dir = fs::join(tempRoot, L"tr-local-key-test-" + std::to_wstring(GetCurrentProcessId()));
        const std::wstring keyPath = fs::join(dir, L"local.key");
        const std::string keyA = settings::generateLocalKey();
        const std::string keyB = settings::generateLocalKey();
        CHECK(settings::isValidLocalKey(keyA));
        CHECK(settings::isValidLocalKey(keyB));
        CHECK(keyA != keyB);
        CHECK(!settings::isValidLocalKey("short"));
        CHECK(settings::writeLocalKey(keyA, keyPath));
        CHECK(settings::readLocalKey(keyPath) == keyA);
        CHECK(settings::writeLocalKey(keyB, keyPath));
        CHECK(settings::readLocalKey(keyPath) == keyB);

        auto applyTestSddl = [](const std::wstring& target, const wchar_t* sddl) -> bool {
            PSECURITY_DESCRIPTOR sd = nullptr;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr) || !sd) {
                return false;
            }
            PACL dacl = nullptr;
            BOOL present = FALSE, defaulted = FALSE;
            bool ok = GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present && dacl &&
                      SetNamedSecurityInfoW(const_cast<LPWSTR>(target.c_str()), SE_FILE_OBJECT,
                                            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                            nullptr, nullptr, dacl, nullptr) == ERROR_SUCCESS;
            LocalFree(sd);
            return ok;
        };

        // Pre-login SYSTEM/Admins-only ACL followed by post-login refresh grants active user access.
        CHECK(applyTestSddl(dir, L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"));
        CHECK(applyTestSddl(keyPath, L"D:P(A;;FA;;;SY)(A;;FA;;;BA)"));
        CHECK(settings::refreshLocalKeyAcl(keyPath));
        CHECK(settings::verifyLocalKeyAcl(dir, true));
        CHECK(settings::verifyLocalKeyAcl(keyPath, true));
        CHECK(settings::readLocalKey(keyPath) == keyB);

        // Unauthorized Users read ACE is rejected by read+write ACL verification and repaired on refresh.
        CHECK(applyTestSddl(keyPath, L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FR;;;BU)"));
        CHECK(settings::verifyLocalKeyAcl(keyPath, false));
        CHECK(!settings::verifyLocalKeyAcl(keyPath, true));
        CHECK(settings::refreshLocalKeyAcl(keyPath));
        CHECK(settings::verifyLocalKeyAcl(keyPath, true));

        settings::removeLocalKey(keyA, keyPath);
        CHECK(settings::readLocalKey(keyPath) == keyB);
        settings::removeLocalKey(keyB, keyPath);
        CHECK(settings::readLocalKey(keyPath).empty());
        RemoveDirectoryW(dir.c_str());
    }

    // 4. Direct Network mDNS TXT contract and live Windows DNS-SD publish/resolve/withdraw
    {
        auto props = buildDirectMdnsTxtProperties("Workstation", "192.168.1.42", 7444, "http");
        CHECK(props.size() == 5);
        CHECK(props[0].first == "name" && props[0].second == "Workstation");
        CHECK(props[1].first == "os" && props[1].second == "Windows");
        CHECK(props[2].first == "host" && props[2].second == "192.168.1.42");
        CHECK(props[3].first == "port" && props[3].second == "7444");
        CHECK(props[4].first == "scheme" && props[4].second == "http");
        for (const auto& [k, v] : props) {
            CHECK(k != "token");
        }
        CHECK(buildDirectMdnsInstanceName("My.PC") == L"My-PC._tailremote._tcp.local");

        const std::string instanceLabel = "TailRemoteTest-" + std::to_string(GetCurrentProcessId());
        const std::wstring expectedInstance = buildDirectMdnsInstanceName(instanceLabel);

        DirectMdnsAdvertiser adv;
        CHECK(!adv.isAdvertising());
        const bool started = adv.start(instanceLabel, "192.168.1.42", 17444, "http");
        CHECK(started);
        CHECK(adv.isAdvertising());

        struct ResolveResult {
            bool matched = false;
            bool sawOsWindows = false;
            bool sawPort = false;
            bool sawToken = false;
        };
        auto resolveInstance = [&](const std::wstring& fullName, ResolveResult& out) -> bool {
            HMODULE dnsapi = GetModuleHandleW(L"dnsapi.dll");
            if (!dnsapi) dnsapi = LoadLibraryW(L"dnsapi.dll");
            if (!dnsapi) return false;
            using FnResolve = DNS_STATUS(WINAPI*)(PDNS_SERVICE_RESOLVE_REQUEST, PDNS_SERVICE_CANCEL);
            using FnResolveCancel = DNS_STATUS(WINAPI*)(PDNS_SERVICE_CANCEL);
            using FnFree = VOID(WINAPI*)(PDNS_SERVICE_INSTANCE);
            auto fnResolve = reinterpret_cast<FnResolve>(GetProcAddress(dnsapi, "DnsServiceResolve"));
            auto fnCancel = reinterpret_cast<FnResolveCancel>(GetProcAddress(dnsapi, "DnsServiceResolveCancel"));
            auto fnFree = reinterpret_cast<FnFree>(GetProcAddress(dnsapi, "DnsServiceFreeInstance"));
            if (!fnResolve || !fnCancel || !fnFree) return false;

            struct ResolveState {
                HANDLE event = nullptr;
                FnFree freeFn = nullptr;
                DNS_SERVICE_CANCEL cancel{};
                std::atomic<bool> matched{false};
                std::atomic<bool> sawOsWindows{false};
                std::atomic<bool> sawPort{false};
                std::atomic<bool> sawToken{false};
                std::atomic<int> refs{2};

                void release() {
                    if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                        if (event) CloseHandle(event);
                        delete this;
                    }
                }

                static VOID WINAPI callback(DWORD status, PVOID ctx, PDNS_SERVICE_INSTANCE inst) {
                    auto* s = static_cast<ResolveState*>(ctx);
                    if (status == ERROR_SUCCESS && inst) {
                        s->matched.store(true, std::memory_order_release);
                        for (DWORD i = 0; i < inst->dwPropertyCount; ++i) {
                            if (!inst->keys[i] || !inst->values[i]) continue;
                            std::wstring k(inst->keys[i]);
                            std::wstring v(inst->values[i]);
                            if (k == L"os" && v == L"Windows") s->sawOsWindows.store(true, std::memory_order_release);
                            if (k == L"port" && v == L"17444") s->sawPort.store(true, std::memory_order_release);
                            if (k == L"token") s->sawToken.store(true, std::memory_order_release);
                        }
                        if (s->freeFn) s->freeFn(inst);
                    }
                    if (s->event) SetEvent(s->event);
                    s->release();
                }
            };

            auto* st = new ResolveState();
            st->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            st->freeFn = fnFree;

            DNS_SERVICE_RESOLVE_REQUEST rreq{};
            rreq.Version = DNS_QUERY_REQUEST_VERSION1;
            rreq.InterfaceIndex = 0;
            rreq.QueryName = const_cast<PWSTR>(fullName.c_str());
            rreq.pResolveCompletionCallback = ResolveState::callback;
            rreq.pQueryContext = st;

            DNS_STATUS rc = fnResolve(&rreq, &st->cancel);
            if (rc == DNS_REQUEST_PENDING) {
                if (st->event && WaitForSingleObject(st->event, 3000) != WAIT_OBJECT_0) {
                    fnCancel(&st->cancel);
                    WaitForSingleObject(st->event, 1000);
                }
                out.matched = st->matched.load(std::memory_order_acquire);
                out.sawOsWindows = st->sawOsWindows.load(std::memory_order_acquire);
                out.sawPort = st->sawPort.load(std::memory_order_acquire);
                out.sawToken = st->sawToken.load(std::memory_order_acquire);
                st->release();
            } else {
                out.matched = st->matched.load(std::memory_order_acquire);
                out.sawOsWindows = st->sawOsWindows.load(std::memory_order_acquire);
                out.sawPort = st->sawPort.load(std::memory_order_acquire);
                out.sawToken = st->sawToken.load(std::memory_order_acquire);
                st->release();
                st->release();
            }
            return out.matched;
        };

        ResolveResult rctx{};
        CHECK(resolveInstance(expectedInstance, rctx));
        CHECK(rctx.sawOsWindows);
        CHECK(rctx.sawPort);
        CHECK(!rctx.sawToken);

        adv.stop();
        CHECK(!adv.isAdvertising());

        ResolveResult afterCtx{};
        CHECK(!resolveInstance(expectedInstance, afterCtx));

        const std::string serveUrl = "https://win-box.tail1234.ts.net:7443";
        auto tsProps = buildDirectMdnsTxtProperties("Workstation", "192.168.1.42", 7443, "https", serveUrl);
        CHECK(tsProps.size() == 3);
        CHECK(tsProps[0].first == "name" && tsProps[0].second == "Workstation");
        CHECK(tsProps[1].first == "os" && tsProps[1].second == "Windows");
        CHECK(tsProps[2].first == "url" && tsProps[2].second == serveUrl);
        for (const auto& [k, v] : tsProps) {
            CHECK(k != "host" && k != "port" && k != "scheme" && k != "token");
        }

        const std::string tsLabel = "TailRemoteTS-" + std::to_string(GetCurrentProcessId());
        const std::wstring tsExpected = buildDirectMdnsInstanceName(tsLabel);
        CHECK(adv.start(tsLabel, {}, 7443, {}, serveUrl));
        CHECK(adv.isAdvertising());

        auto resolveTailscale = [&](const std::wstring& fullName) -> bool {
            HMODULE dnsapi = GetModuleHandleW(L"dnsapi.dll");
            if (!dnsapi) dnsapi = LoadLibraryW(L"dnsapi.dll");
            if (!dnsapi) return false;
            using FnResolve = DNS_STATUS(WINAPI*)(PDNS_SERVICE_RESOLVE_REQUEST, PDNS_SERVICE_CANCEL);
            using FnResolveCancel = DNS_STATUS(WINAPI*)(PDNS_SERVICE_CANCEL);
            using FnFree = VOID(WINAPI*)(PDNS_SERVICE_INSTANCE);
            auto fnResolve = reinterpret_cast<FnResolve>(GetProcAddress(dnsapi, "DnsServiceResolve"));
            auto fnCancel = reinterpret_cast<FnResolveCancel>(GetProcAddress(dnsapi, "DnsServiceResolveCancel"));
            auto fnFree = reinterpret_cast<FnFree>(GetProcAddress(dnsapi, "DnsServiceFreeInstance"));
            if (!fnResolve || !fnCancel || !fnFree) return false;

            struct TsState {
                HANDLE event = nullptr;
                FnFree freeFn = nullptr;
                DNS_SERVICE_CANCEL cancel{};
                std::atomic<bool> ok{false};
                std::atomic<int> refs{2};
                void release() {
                    if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                        if (event) CloseHandle(event);
                        delete this;
                    }
                }
                static VOID WINAPI cb(DWORD status, PVOID ctx, PDNS_SERVICE_INSTANCE inst) {
                    auto* s = static_cast<TsState*>(ctx);
                    if (status == ERROR_SUCCESS && inst) {
                        bool sawOs = false, sawUrl = false, sawBad = false;
                        for (DWORD i = 0; i < inst->dwPropertyCount; ++i) {
                            if (!inst->keys[i] || !inst->values[i]) continue;
                            std::wstring k(inst->keys[i]);
                            std::wstring v(inst->values[i]);
                            if (k == L"os" && v == L"Windows") sawOs = true;
                            if (k == L"url" && v == L"https://win-box.tail1234.ts.net:7443") sawUrl = true;
                            if (k == L"host" || k == L"port" || k == L"scheme" || k == L"token") sawBad = true;
                        }
                        if (inst->wPort == 7443 && sawOs && sawUrl && !sawBad) {
                            s->ok.store(true, std::memory_order_release);
                        }
                        if (s->freeFn) s->freeFn(inst);
                    }
                    if (s->event) SetEvent(s->event);
                    s->release();
                }
            };

            auto* st = new TsState();
            st->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            st->freeFn = fnFree;

            DNS_SERVICE_RESOLVE_REQUEST rreq{};
            rreq.Version = DNS_QUERY_REQUEST_VERSION1;
            rreq.InterfaceIndex = 0;
            rreq.QueryName = const_cast<PWSTR>(fullName.c_str());
            rreq.pResolveCompletionCallback = TsState::cb;
            rreq.pQueryContext = st;

            bool ok = false;
            DNS_STATUS rc = fnResolve(&rreq, &st->cancel);
            if (rc == DNS_REQUEST_PENDING) {
                if (st->event && WaitForSingleObject(st->event, 3000) != WAIT_OBJECT_0) {
                    fnCancel(&st->cancel);
                    WaitForSingleObject(st->event, 1000);
                }
                ok = st->ok.load(std::memory_order_acquire);
                st->release();
            } else {
                ok = st->ok.load(std::memory_order_acquire);
                st->release();
                st->release();
            }
            return ok;
        };

        CHECK(resolveTailscale(tsExpected));
        adv.stop();
        CHECK(!adv.isAdvertising());
        bool tsCleared = false;
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (!resolveTailscale(tsExpected)) {
                tsCleared = true;
                break;
            }
            Sleep(100);
        }
        CHECK(tsCleared);
    }

    {
        auto emptyDoc = JsonDoc::parse("{}");
        auto unsetNoTS = parseDirectConfig(emptyDoc.root(), false);
        CHECK(unsetNoTS.enabled);
        CHECK(unsetNoTS.port == DirectConfig::kDefaultPort);

        auto unsetWithTS = parseDirectConfig(emptyDoc.root(), true);
        CHECK(!unsetWithTS.enabled);
        CHECK(unsetWithTS.port == DirectConfig::kDefaultPort);

        auto missingBoolDoc = JsonDoc::parse(R"({"directNetwork":{"port":8444}})");
        CHECK(parseDirectConfig(missingBoolDoc.root(), false).enabled);
        CHECK(!parseDirectConfig(missingBoolDoc.root(), true).enabled);

        auto explicitFalseDoc = JsonDoc::parse(R"({"directNetwork":{"enabled":false,"port":7444,"token":"A3K9M7"}})");
        auto explicitFalseNoTS = parseDirectConfig(explicitFalseDoc.root(), false);
        CHECK(!explicitFalseNoTS.enabled);
        CHECK(explicitFalseNoTS.token == "A3K9M7");

        auto partialFalseDoc = JsonDoc::parse(R"({"directNetwork":{"enabled":false}})");
        auto partialFalseNoTS = parseDirectConfig(partialFalseDoc.root(), false);
        CHECK(!partialFalseNoTS.enabled);
        CHECK(partialFalseNoTS.port == DirectConfig::kDefaultPort);

        auto explicitTrueDoc = JsonDoc::parse(R"({"directNetwork":{"enabled":true,"port":8444,"token":"B4M7N9"}})");
        auto explicitTrueWithTS = parseDirectConfig(explicitTrueDoc.root(), true);
        CHECK(explicitTrueWithTS.enabled);
        CHECK(explicitTrueWithTS.port == 8444);
        CHECK(explicitTrueWithTS.token == "B4M7N9");
    }

    std::puts("test_direct_network: ALL PASSED");
    return 0;
}
