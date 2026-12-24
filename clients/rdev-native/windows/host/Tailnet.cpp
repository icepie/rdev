#include "Tailnet.h"
#include "WinFs.h"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <thread>

namespace tv {
namespace {
struct Handle {
    HANDLE h = nullptr;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

struct ScHandle {
    SC_HANDLE h = nullptr;
    ~ScHandle() { if (h) CloseServiceHandle(h); }
};

std::wstring queryTailscaleServiceBinaryPath() {
    ScHandle scm{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!scm.h) return {};
    ScHandle svc{OpenServiceW(scm.h, L"Tailscale", SERVICE_QUERY_CONFIG)};
    if (!svc.h) return {};
    DWORD needed = 0;
    if (QueryServiceConfigW(svc.h, nullptr, 0, &needed) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0) {
        return {};
    }
    std::vector<BYTE> buf(needed);
    auto* cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buf.data());
    if (!QueryServiceConfigW(svc.h, cfg, needed, &needed) || !cfg->lpBinaryPathName) {
        return {};
    }
    return cfg->lpBinaryPathName;
}

std::wstring resolveTailscaleExe() {
    PWSTR programFiles = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programFiles)) && programFiles) {
        auto exe = fs::join(fs::join(programFiles, L"Tailscale"), L"tailscale.exe");
        CoTaskMemFree(programFiles);
        if (fs::isRegularFile(exe)) return exe;
    } else if (programFiles) {
        CoTaskMemFree(programFiles);
    }
    auto exe = tailscaleCliFromServiceBinaryPath(queryTailscaleServiceBinaryPath());
    if (!exe.empty() && fs::isRegularFile(exe)) return exe;
    return {};
}
} // namespace

bool isTailscaleInstalled() {
    return !resolveTailscaleExe().empty();
}

std::wstring executableDirectory() {
    std::wstring path(32768, L'\0');
    auto n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (!n || n == path.size()) return {};
    path.resize(n);
    return fs::parentPath(path);
}

bool tailscale(std::wstring args, std::string& output, std::string& err, TailnetErrKind* kindOut) {
    output.clear();
    if (kindOut) *kindOut = TailnetErrKind::None;
    auto fail = [&](TailnetErrKind kind, const char* msg) {
        if (kindOut) *kindOut = kind;
        err = msg;
        return false;
    };
    auto exe = resolveTailscaleExe();
    if (exe.empty())
        return fail(TailnetErrKind::Fatal, "Install Tailscale for Windows");
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    Handle reader, writer;
    if (!CreatePipe(&reader.h, &writer.h, &sa, 0))
        return fail(TailnetErrKind::Fatal, "Cannot create Tailscale pipe");
    SetHandleInformation(reader.h, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    Handle discard{CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    si.hStdError = discard.h;
    si.hStdOutput = writer.h;
    PROCESS_INFORMATION pi{};
    auto cmd = L"\"" + exe + L"\" " + args;
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return fail(TailnetErrKind::Fatal, "Install Tailscale for Windows");
    Handle proc{pi.hProcess}, thread{pi.hThread};
    CloseHandle(writer.h); writer.h = nullptr;
    auto end = GetTickCount64() + 8000;
    for (;;) {
        DWORD available = 0, read = 0;
        if (!PeekNamedPipe(reader.h, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available) {
            char buf[8192];
            if (!ReadFile(reader.h, buf, std::min<DWORD>(available, sizeof(buf)), &read, nullptr)) break;
            output.append(buf, read);
        } else if (WaitForSingleObject(proc.h, 20) == WAIT_OBJECT_0) {
            // Output can arrive between PeekNamedPipe and the process exiting.
            if (!PeekNamedPipe(reader.h, nullptr, 0, nullptr, &available, nullptr) || !available) break;
        }
        if (GetTickCount64() > end || output.size() > 4 * 1024 * 1024) {
            TerminateProcess(proc.h, 1);
            return fail(TailnetErrKind::Transient, "Tailscale timed out");
        }
    }
    WaitForSingleObject(proc.h, 1000);
    DWORD status = 1;
    GetExitCodeProcess(proc.h, &status);
    if (status) return fail(TailnetErrKind::Transient, "Tailscale command failed");
    return true;
}

std::string TailnetPeer::activeNetworkPath() const {
    auto trim = [](const std::string& s) -> std::string {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return {};
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };
    if (!trim(curAddr).empty()) return "direct";
    if (active) {
        if (auto r = trim(relay); !r.empty()) return "relay:" + r;
    }
    return {};
}

TailnetResult readTailnet() {
    TailnetResult out;
    std::string raw;
    if (!tailscale(L"status --json", raw, out.error, &out.errKind)) return out;
    auto stateDoc = JsonDoc::parse(raw);
    auto state = stateDoc.root();
    const std::string backendState = state.isObject() ? state.str("BackendState") : std::string{};
    if (backendState == "Starting") {
        out.errKind = TailnetErrKind::Transient;
        out.error = "Tailscale is reconnecting...";
        return out;
    }
    if (backendState != "Running") {
        out.errKind = TailnetErrKind::Fatal;
        out.error = "Connect to Tailscale";
        return out;
    }
    auto self = state["Self"];
    std::string dns = self.str("DNSName");
    if (dns.ends_with('.')) dns.pop_back();
    if (dns.empty()) {
        out.errKind = TailnetErrKind::Fatal;
        out.error = "Tailscale DNS unavailable";
        return out;
    }
    out.net.authority = dns + ":7443";
    self["TailscaleIPs"].forEachArray([&](JsonVal item) {
        auto ip = item.str();
        if (ip.empty()) return;
        out.net.selfIps.push_back(ip);
        if (out.net.ip.empty() && ip.find(':') == std::string::npos) out.net.ip = std::move(ip);
    });
    if (out.net.ip.empty()) {
        out.errKind = TailnetErrKind::Fatal;
        out.error = "Tailscale IPv4 unavailable";
        return out;
    }
    if (!self.boolean("Online", true)) {
        out.errKind = TailnetErrKind::Transient;
        out.error = "Tailscale is reconnecting...";
        return out;
    }
    state["CertDomains"].forEachArray([&](JsonVal item) {
        auto domain = item.str();
        if (!domain.empty()) out.net.certDomains.push_back(std::move(domain));
    });
    state["Peer"].forEachObject([&](std::string_view, JsonVal node) {
        auto name = node.str("DNSName");
        if (name.ends_with('.')) name.pop_back();
        TailnetPeer peer;
        peer.id = node.str("ID");
        peer.hostName = node.str("HostName");
        peer.name = resolvePeerDisplayName(peer.hostName, name);
        peer.dns = name;
        peer.os = node.str("OS");
        peer.curAddr = node.str("CurAddr");
        peer.relay = node.str("Relay");
        peer.lastSeen = node.str("LastSeen");
        peer.online = node.boolean("Online", false);
        peer.active = node.boolean("Active", false);
        node["TailscaleIPs"].forEachArray([&](JsonVal ip) {
            if (ip.isString()) peer.ips.push_back(ip.str());
        });
        out.net.peers.push_back(std::move(peer));
    });
    return out;
}

bool configureServe(const Tailnet& net, std::string& err, TailnetErrKind* kindOut) {
    return configureServeWith(net, err, kindOut, tailscale);
}
} // namespace tv
