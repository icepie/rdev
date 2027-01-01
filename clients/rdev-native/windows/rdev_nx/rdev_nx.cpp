#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <tlhelp32.h>
#include "ed25519.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include "Json.h"
#include "nx.h"

#ifndef TAILREMOTE_VERSION
#define TAILREMOTE_VERSION "dev"
#endif

static void log_line(const std::string& line) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::fprintf(stderr, "%02u:%02u:%02u rdev-client-nx: %s\n",
                 st.wHour, st.wMinute, st.wSecond, line.c_str());
    std::fflush(stderr);
}

static std::wstring wide_from_utf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

static std::string utf8_from_wide(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
        }
    }
    return out;
}

static std::string random_hex(size_t bytes) {
    std::vector<unsigned char> buf(bytes);
    if (BCryptGenRandom(nullptr, buf.data(), (ULONG)buf.size(), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes * 2);
    for (unsigned char b : buf) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 15]);
    }
    return out;
}

class Sha256 {
public:
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return;
        DWORD obj_len = 0, cb = 0;
        if (BCryptGetProperty(alg_, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof(obj_len), &cb, 0) != 0) return;
        obj_.resize(obj_len);
        ok_ = BCryptCreateHash(alg_, &hash_, obj_.data(), (ULONG)obj_.size(), nullptr, 0, 0) == 0;
    }
    ~Sha256() {
        if (hash_) BCryptDestroyHash(hash_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
    }
    bool update(const void* data, size_t len) {
        return ok_ && BCryptHashData(hash_, (PUCHAR)data, (ULONG)len, 0) == 0;
    }
    bool finish(std::string& hex) {
        if (!ok_) return false;
        unsigned char digest[32];
        if (BCryptFinishHash(hash_, digest, sizeof(digest), 0) != 0) return false;
        ok_ = false;
        static const char* h = "0123456789abcdef";
        hex.clear();
        for (unsigned char b : digest) {
            hex.push_back(h[b >> 4]);
            hex.push_back(h[b & 15]);
        }
        return true;
    }
private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    std::vector<unsigned char> obj_;
    bool ok_ = false;
};

static std::string sha256_file(HANDLE file, int64_t limit) {
    LARGE_INTEGER zero{};
    LARGE_INTEGER saved{};
    if (!SetFilePointerEx(file, zero, &saved, FILE_CURRENT)) return {};
    LARGE_INTEGER pos{};
    if (!SetFilePointerEx(file, zero, &pos, FILE_BEGIN)) return {};
    Sha256 h;
    std::vector<unsigned char> buf(65536);
    int64_t total = 0;
    bool ok = true;
    for (;;) {
        if (limit >= 0 && total >= limit) break;
        DWORD want = (DWORD)buf.size();
        if (limit >= 0 && (int64_t)want > limit - total) want = (DWORD)(limit - total);
        DWORD got = 0;
        if (!ReadFile(file, buf.data(), want, &got, nullptr)) { ok = false; break; }
        if (got == 0) break;
        total += got;
        if (!h.update(buf.data(), got)) { ok = false; break; }
    }
    SetFilePointerEx(file, saved, nullptr, FILE_BEGIN);
    if (!ok) return {};
    std::string out;
    if (!h.finish(out)) return {};
    return out;
}

static std::wstring join_wide(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (name.find(L':') == 0 || (!name.empty() && name[0] == L'/')) return name;
    wchar_t last = dir.back();
    if (last == L'\\' || last == L'/') return dir + name;
    return dir + L"\\" + name;
}

static std::wstring parent_wide(const std::wstring& path) {
    size_t end = path.size();
    while (end > 1 && (path[end - 1] == L'\\' || path[end - 1] == L'/')) --end;
    size_t slash = path.find_last_of(L"\\/", end - 1);
    if (slash == std::wstring::npos) return L".";
    if (slash == 0) return L"\\";
    if (slash == 2 && path[1] == L':') return path.substr(0, 3);
    return path.substr(0, slash);
}

static std::string modtime_iso(const FILETIME& ft) {
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&ft, &st)) return "1970-01-01T00:00:00Z";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

static std::string select_http_or_ws_base(const std::string& server) {
    std::string best;
    int best_prio = 0;
    size_t pos = 0;
    while (pos < server.size()) {
        size_t comma = server.find(',', pos);
        std::string part = server.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        pos = (comma == std::string::npos) ? server.size() : comma + 1;
        size_t b = part.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) continue;
        size_t e = part.find_last_not_of(" \t\r\n");
        part = part.substr(b, e - b + 1);
        while (!part.empty() && part.back() == '/') part.pop_back();
        if (part.empty()) continue;
        std::string lower = part;
        for (char& c : lower) c = (char)std::tolower((unsigned char)c);
        int prio = 0;
        if (lower.rfind("wss://", 0) == 0 || lower.rfind("https://", 0) == 0) prio = 3;
        else if (lower.rfind("ws://", 0) == 0 || lower.rfind("http://", 0) == 0) prio = 2;
        else if (lower.rfind("tcp://", 0) == 0 || lower.rfind("kcp://", 0) == 0 || lower.rfind("udp://", 0) == 0) prio = 0;
        else if (lower.find("://") == std::string::npos) prio = 1;
        if (prio > best_prio) {
            best_prio = prio;
            best = part;
        }
    }
    return best;
}

static std::string ws_url(const std::string& server, const std::string& path, const std::string& query = {}) {
    std::string base = select_http_or_ws_base(server);
    if (base.empty()) return {};
    if (base.rfind("http://", 0) == 0) base.replace(0, 7, "ws://");
    else if (base.rfind("https://", 0) == 0) base.replace(0, 8, "wss://");
    else if (base.rfind("ws://", 0) != 0 && base.rfind("wss://", 0) != 0) base = "ws://" + base;
    return base + path + (query.empty() ? "" : "?" + query);
}

static bool parse_ws_url(const std::string& url, bool& secure, std::wstring& host, INTERNET_PORT& port, std::wstring& path) {
    secure = false;
    size_t start = 0;
    if (url.rfind("wss://", 0) == 0) { secure = true; start = 6; }
    else if (url.rfind("ws://", 0) == 0) { start = 5; }
    else return false;
    size_t slash = url.find_first_of("/?", start);
    std::string authority = url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    std::string tail = slash == std::string::npos ? "/" : url.substr(slash);
    if (tail[0] == '?') tail = "/" + tail;
    std::string host_part = authority;
    int port_num = secure ? 443 : 80;
    size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        host_part = authority.substr(0, colon);
        port_num = std::atoi(authority.c_str() + colon + 1);
        if (port_num <= 0) return false;
    } else if (colon != std::string::npos) {
        size_t close = authority.rfind(']');
        if (close != std::string::npos && close + 1 < authority.size() && authority[close + 1] == ':') {
            host_part = authority.substr(0, close + 1);
            port_num = std::atoi(authority.c_str() + close + 2);
        }
    }
    host = wide_from_utf8(host_part);
    path = wide_from_utf8(tail);
    port = (INTERNET_PORT)port_num;
    return !host.empty() && !path.empty();
}

class Ws {
public:
    std::atomic<uint64_t> io{0};
    ~Ws() { close(); }
    bool open(const std::string& url, std::string& err) {
        bool secure = false;
        std::wstring host, path;
        INTERNET_PORT port = 0;
        if (!parse_ws_url(url, secure, host, port, path)) { err = "invalid ws url"; return false; }
        session_ = WinHttpOpen(L"rdev-client-nx/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session_) { err = "WinHttpOpen failed"; return false; }
        WinHttpSetTimeouts(session_, 5000, 5000, 500, 500);
        connect_ = WinHttpConnect(session_, host.c_str(), port, 0);
        if (!connect_) { err = "WinHttpConnect failed"; close(); return false; }
        request_ = WinHttpOpenRequest(connect_, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
        if (!request_) { err = "WinHttpOpenRequest failed"; close(); return false; }
        if (!WinHttpSetOption(request_, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
            !WinHttpSendRequest(request_, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(request_, nullptr)) {
            err = "websocket upgrade failed";
            close();
            return false;
        }
        ws_ = WinHttpWebSocketCompleteUpgrade(request_, 0);
        if (!ws_) { err = "WinHttpWebSocketCompleteUpgrade failed"; close(); return false; }
        WinHttpCloseHandle(request_);
        request_ = nullptr;
        return true;
    }
    bool send(const void* data, size_t len, bool binary) {
        if (uint64_t link = io.load()) {
            int sent = nx_io_write(link, data, len, binary);
            if (sent) return sent > 0;
        }
        if (!ws_) return false;
        std::lock_guard<std::mutex> lock(send_mu_);
        const unsigned char* p = (const unsigned char*)data;
        const size_t chunk = 32768;
        if (len == 0) {
            DWORD rc = WinHttpWebSocketSend(ws_, binary ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE
                                                        : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                            nullptr, 0);
            return rc == ERROR_SUCCESS;
        }
        size_t off = 0;
        while (off < len) {
            DWORD n = (DWORD)std::min(chunk, len - off);
            bool last = off + n >= len;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
            if (binary) type = last ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE;
            else type = last ? WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE;
            DWORD rc = WinHttpWebSocketSend(ws_, type, (void*)(p + off), n);
            if (rc != ERROR_SUCCESS) return false;
            off += n;
        }
        return true;
    }
    /* 1 = complete message, 0 = timeout, -1 = closed/error */
    int recv(std::string& out) {
        if (!ws_) return -1;
        out.clear();
        std::vector<char> buf(65536);
        for (;;) {
            DWORD got = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
            DWORD rc = WinHttpWebSocketReceive(ws_, buf.data(), (DWORD)buf.size(), &got, &type);
            if (rc == ERROR_WINHTTP_TIMEOUT) return 0;
            if (rc != ERROR_SUCCESS) return -1;
            if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) return -1;
            out.append(buf.data(), got);
            if (out.size() > (32u << 20)) return -1;
            if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
                type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) return 1;
        }
    }
    void close() {
        if (ws_) {
            WinHttpWebSocketClose(ws_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            WinHttpCloseHandle(ws_);
            ws_ = nullptr;
        }
        if (request_) { WinHttpCloseHandle(request_); request_ = nullptr; }
        if (connect_) { WinHttpCloseHandle(connect_); connect_ = nullptr; }
        if (session_) { WinHttpCloseHandle(session_); session_ = nullptr; }
    }
private:
    HINTERNET session_ = nullptr, connect_ = nullptr, request_ = nullptr, ws_ = nullptr;
    std::mutex send_mu_;
};

struct TermSession {
    std::string id;
    Ws* ws = nullptr;
    HPCON hpc = nullptr;
    HANDLE proc = nullptr;
    HANDLE in_w = nullptr;
    HANDLE out_r = nullptr;
    HANDLE err_r = nullptr;
    bool is_pty = false;
    std::mutex mu;
    std::atomic<bool> closing{false};
    std::thread thread;
};

struct Upload {
    std::string id;
    std::string path_utf8;
    std::wstring path;
    std::wstring part;
    HANDLE file = INVALID_HANDLE_VALUE;
    int64_t offset = 0;
    int64_t size = 0;
    std::string sha256;
};

struct ForwardF {
    std::string id;
    SOCKET sock = INVALID_SOCKET;
    bool started = false;
    bool closed = false;
    std::thread thread;
    bool thread_started = false;
};

struct ListenerF {
    std::string id;
    SOCKET sock = INVALID_SOCKET;
    bool closed = false;
    std::thread thread;
    bool thread_started = false;
};

struct Runtime {
    std::string server, client_id, password, display_name, identity, proof, instance_id;
    uint64_t telemetry_collector = 0;
    std::string shell, local_addr, local_key;
    bool local_host_available = false;
    int reconnect_min_ms = 1000;
    int reconnect_max_ms = 30000;
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::condition_variable cv;
    std::unordered_map<std::string, std::shared_ptr<TermSession>> terminals;
    std::unordered_map<std::string, std::shared_ptr<Upload>> uploads;
    Ws* active_ws = nullptr;
    std::mutex telemetry_mu;
    int telemetry_interval_ms = 15000;
    bool telemetry_detail = false;
    int64_t telemetry_next_ms = 0;
    std::unordered_map<std::string, std::shared_ptr<ForwardF>> forwards;
    std::unordered_map<std::string, std::shared_ptr<ListenerF>> listeners;
    std::vector<std::thread> download_threads;
    std::vector<std::thread> update_threads;
};

static void send_text(Ws* ws, const std::string& text) {
    if (ws) (void)ws->send(text.data(), text.size(), false);
}

static void send_binary(Ws* ws, uint8_t type, const std::string& id, const void* data, size_t len) {
    if (!ws || id.size() > 255) return;
    std::string frame;
    frame.resize(2 + id.size() + len);
    frame[0] = (char)type;
    frame[1] = (char)id.size();
    std::memcpy(frame.data() + 2, id.data(), id.size());
    if (len) std::memcpy(frame.data() + 2 + id.size(), data, len);
    (void)ws->send(frame.data(), frame.size(), true);
}

static bool send_binary_offset(Ws* ws, uint8_t type, const std::string& id, int64_t offset,
                               const void* data, size_t len) {
    if (!ws || id.size() > 255) return false;
    std::string frame;
    frame.resize(10 + id.size() + len);
    frame[0] = (char)type;
    frame[1] = (char)id.size();
    std::memcpy(frame.data() + 2, id.data(), id.size());
    uint64_t uoff = (uint64_t)offset;
    for (int i = 0; i < 8; ++i) frame[2 + id.size() + i] = (char)(uoff >> (56 - i * 8));
    if (len) std::memcpy(frame.data() + 10 + id.size(), data, len);
    return ws->send(frame.data(), frame.size(), true);
}

static void send_transfer_error(Ws* ws, const std::string& task, const std::string& path,
                                const std::string& error) {
    send_text(ws, "{\"type\":\"file_transfer_error\",\"taskId\":\"" + json_escape(task) +
                  "\",\"path\":\"" + json_escape(path) + "\",\"error\":\"" +
                  json_escape(error) + "\"}");
}

static bool spawn_terminal(Runtime& rt, const std::string& command, const std::string& cwd,
                           const std::string& subsystem, const std::string& term_name, int rows, int cols, bool request_pty,
                           HPCON& hpc, HANDLE& in_w, HANDLE& out_r, HANDLE& err_r,
                           HANDLE& proc, bool& is_pty) {
    auto find_sftp = []() -> std::string {
        const char* env = std::getenv("RDEV_SFTP_SERVER");
        if (env && env[0]) {
            std::wstring w = wide_from_utf8(env);
            if (GetFileAttributesW(w.c_str()) != INVALID_FILE_ATTRIBUTES) return env;
        }
        const wchar_t* candidates[] = {
            L"C:\\Windows\\System32\\OpenSSH\\sftp-server.exe",
            L"C:\\Program Files\\OpenSSH\\sftp-server.exe",
        };
        for (auto c : candidates) {
            if (GetFileAttributesW(c) != INVALID_FILE_ATTRIBUTES) return utf8_from_wide(c);
        }
        wchar_t found[MAX_PATH];
        if (SearchPathW(nullptr, L"sftp-server.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
            return utf8_from_wide(found);
        }
        return {};
    };
    std::string sftp_path;
    if (subsystem == "sftp") {
        sftp_path = find_sftp();
        if (sftp_path.empty()) return false;
    }
    bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
    bool use_pty = request_pty && !wine;
    is_pty = use_pty;
    hpc = nullptr;
    err_r = nullptr;
    HANDLE in_r = nullptr, out_w = nullptr, err_w = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0)) return false;
    if (!use_pty && !CreatePipe(&err_r, &err_w, &sa, 0)) {
        CloseHandle(in_r); CloseHandle(in_w); CloseHandle(out_r); CloseHandle(out_w);
        return false;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    if (err_r) SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = nullptr;
    std::vector<unsigned char> attr_buf;
    if (use_pty) {
        COORD size{(SHORT)std::max(1, cols), (SHORT)std::max(1, rows)};
        if (FAILED(CreatePseudoConsole(size, in_r, out_w, 0, &hpc))) {
            CloseHandle(in_r); CloseHandle(in_w); CloseHandle(out_r); CloseHandle(out_w);
            return false;
        }
        CloseHandle(in_r);
        CloseHandle(out_w);
        in_r = nullptr;
        out_w = nullptr;
        SIZE_T attr_size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
        attr_buf.resize(attr_size);
        attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf.data();
        if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) ||
            !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), nullptr, nullptr)) {
            if (hpc) { ClosePseudoConsole(hpc); hpc = nullptr; }
            CloseHandle(in_r); CloseHandle(in_w); CloseHandle(out_r); CloseHandle(out_w);
            return false;
        }
    }
    std::string command_line;
    if (subsystem == "sftp") {
        command_line = "\"" + sftp_path + "\"";
    } else {
        std::string shell = rt.shell;
        if (shell.empty()) {
            const char* comspec = std::getenv("COMSPEC");
            shell = comspec && comspec[0] ? comspec : "cmd.exe";
        }
        std::string lower = shell;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c){ return (char)std::tolower(c); });
        bool powershell = lower.find("powershell") != std::string::npos || lower.find("pwsh") != std::string::npos;
        command_line = "\"" + shell + "\"";
        if (!command.empty()) {
            command_line += powershell ? " -NoLogo -Command \"" : " /d /s /c \"";
            for (char c : command) {
                if (c == '"') command_line += "\\\"";
                else command_line.push_back(c);
            }
            command_line += "\"";
        } else if (request_pty && wine && !powershell) {
            command_line += " /Q /K";
        }
    }
    std::wstring cmdline = wide_from_utf8(command_line);
    std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
    mutable_cmd.push_back(L'\0');
    SetEnvironmentVariableW(L"TERM", wide_from_utf8(term_name.empty() ? "xterm-256color" : term_name).c_str());
    SetEnvironmentVariableW(L"COLORTERM", L"truecolor");
    SetEnvironmentVariableW(L"TERM_PROGRAM", L"RDev");
    SetEnvironmentVariableW(L"RDEV_IMAGE_PROTOCOLS", L"sixel,iterm2,kitty");
    std::wstring wcwd = wide_from_utf8(cwd);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    if (!use_pty) {
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = in_r;
        si.StartupInfo.hStdOutput = out_w;
        si.StartupInfo.hStdError = request_pty ? out_w : err_w;
    } else {
        si.lpAttributeList = attrs;
    }
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, use_pty ? FALSE : TRUE,
                             use_pty ? EXTENDED_STARTUPINFO_PRESENT : (wine ? 0 : CREATE_NO_WINDOW), nullptr,
                             wcwd.empty() ? nullptr : wcwd.c_str(), &si.StartupInfo, &pi);
    if (in_r) CloseHandle(in_r);
    if (out_w) CloseHandle(out_w);
    if (err_w) CloseHandle(err_w);
    if (attrs) {
        DeleteProcThreadAttributeList(attrs);
    }
    if (!ok) {
        if (hpc) { ClosePseudoConsole(hpc); hpc = nullptr; }
        CloseHandle(in_w); CloseHandle(out_r);
        if (err_r) CloseHandle(err_r);
        return false;
    }
    CloseHandle(pi.hThread);
    proc = pi.hProcess;
    return true;
}

static void start_terminal(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    std::string id = root.str("sessionId");
    if (id.empty()) return;
    std::string command = root.str("command");
    std::string subsystem = root.str("subsystem");
    std::string cwd = root.str("cwd");
    std::string term = root.str("term");
    int rows = (int)root.i64("rows", 24);
    int cols = (int)root.i64("cols", 80);
    bool request_pty = root.boolean("pty", false);
    auto session = std::make_shared<TermSession>();
    session->id = id;
    session->ws = ws;
    if (!spawn_terminal(rt, command, cwd, subsystem, term, rows, cols, request_pty,
                        session->hpc, session->in_w, session->out_r, session->err_r,
                        session->proc, session->is_pty)) {
        send_text(ws, "{\"type\":\"close\",\"sessionId\":\"" + json_escape(id) + "\",\"error\":\"session start failed\"}");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        rt.terminals[id] = session;
    }
    session->thread = std::thread([&rt, session]() {
        std::vector<char> buf(16384);
        auto drain = [&](HANDLE h, uint8_t type) -> bool {
            if (!h) return false;
            DWORD avail = 0;
            if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) return false;
            DWORD got = 0;
            DWORD want = std::min<DWORD>(avail, (DWORD)buf.size());
            if (ReadFile(h, buf.data(), want, &got, nullptr) && got > 0) {
                send_binary(session->ws, type, session->id, buf.data(), got);
                return true;
            }
            return false;
        };
        for (;;) {
            bool did = drain(session->out_r, 0x01);
            if (session->err_r) did = drain(session->err_r, 0x02) || did;
            if (did) continue;
            if (WaitForSingleObject(session->proc, 0) == WAIT_OBJECT_0) {
                while (drain(session->out_r, 0x01)) {}
                while (session->err_r && drain(session->err_r, 0x02)) {}
                break;
            }
            if (session->closing.load()) {
                TerminateProcess(session->proc, 1);
            }
            Sleep(5);
        }
        DWORD code = 0;
        WaitForSingleObject(session->proc, 1000);
        GetExitCodeProcess(session->proc, &code);
        send_text(session->ws, "{\"type\":\"exit_code\",\"sessionId\":\"" + json_escape(session->id) +
                               "\",\"exitCode\":" + std::to_string((int)code) + "}");
        send_text(session->ws, "{\"type\":\"close\",\"sessionId\":\"" + json_escape(session->id) + "\"}");
        {
            std::lock_guard<std::mutex> lock(rt.mu);
            auto it = rt.terminals.find(session->id);
            if (it != rt.terminals.end() && it->second == session) rt.terminals.erase(it);
        }
        rt.cv.notify_all();
        if (session->hpc) {
            ClosePseudoConsole(session->hpc);
            session->hpc = nullptr;
        }
        if (session->in_w) CloseHandle(session->in_w);
        CloseHandle(session->out_r);
        if (session->err_r) CloseHandle(session->err_r);
        CloseHandle(session->proc);
    });
    session->thread.detach();
}

static void terminal_input(Runtime& rt, const std::string& id, const void* data, size_t len) {
    std::lock_guard<std::mutex> lock(rt.mu);
    auto it = rt.terminals.find(id);
    if (it == rt.terminals.end() || it->second->closing.load() || !it->second->in_w) return;
    DWORD written = 0;
    WriteFile(it->second->in_w, data, (DWORD)len, &written, nullptr);
}

static void terminal_stdin_close(Runtime& rt, const std::string& id) {
    if (std::getenv("RDEV_NX_DEBUG")) log_line("terminal stdin_close " + id);
    std::lock_guard<std::mutex> lock(rt.mu);
    auto it = rt.terminals.find(id);
    if (it == rt.terminals.end()) return;
    if (!it->second->is_pty && it->second->in_w) {
        CloseHandle(it->second->in_w);
        it->second->in_w = nullptr;
    }
}

static void terminal_resize(Runtime& rt, const std::string& id, int rows, int cols) {
    std::lock_guard<std::mutex> lock(rt.mu);
    auto it = rt.terminals.find(id);
    if (it != rt.terminals.end() && it->second->hpc) {
        ResizePseudoConsole(it->second->hpc, COORD{(SHORT)std::max(1, cols), (SHORT)std::max(1, rows)});
    }
}

static void terminal_close(Runtime& rt, const std::string& id) {
    if (std::getenv("RDEV_NX_DEBUG")) log_line("terminal close " + id);
    std::lock_guard<std::mutex> lock(rt.mu);
    auto it = rt.terminals.find(id);
    if (it != rt.terminals.end()) {
        it->second->closing.store(true);
        TerminateProcess(it->second->proc, 1);
        if (!it->second->is_pty && it->second->in_w) {
            CloseHandle(it->second->in_w);
            it->second->in_w = nullptr;
        }
    }
}

static bool valid_sha256(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    return true;
}

static std::string ieq_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c){ return (char)std::tolower(c); });
    return s;
}

static bool ensure_parent_dirs(const std::wstring& path) {
    std::wstring parent = parent_wide(path);
    if (parent.empty() || parent == L"." || parent == L"\\") return true;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(parent), ec);
    return !ec;
}

struct ListEntry {
    std::wstring name;
    std::wstring full;
    bool is_dir = false;
    int64_t size = 0;
    std::string mod;
};

static bool remove_tree_wide(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileW(path.c_str()) != 0;
    std::wstring pattern = join_wide(path, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (!remove_tree_wide(join_wide(path, fd.cFileName))) {
                FindClose(find);
                return false;
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return RemoveDirectoryW(path.c_str()) != 0;
}

static void handle_file_list(Ws* ws, const tv::JsonVal& root) {
    std::string request_id = root.str("requestId");
    std::string path_utf8 = root.str("path");
    if (path_utf8.empty()) {
        const char* home = std::getenv("USERPROFILE");
        path_utf8 = home && home[0] ? home : ".";
    }
    int64_t offset = root.i64("offset", 0);
    int64_t limit = root.i64("size", 200);
    if (offset < 0) offset = 0;
    if (limit <= 0) limit = 200;
    if (limit > 2000) limit = 2000;
    std::wstring dir = wide_from_utf8(path_utf8);
    std::vector<ListEntry> entries;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(join_wide(dir, L"*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        send_text(ws, "{\"type\":\"file_list_result\",\"requestId\":\"" + json_escape(request_id) +
                      "\",\"path\":\"" + json_escape(path_utf8) + "\",\"error\":\"" +
                      json_escape("cannot list directory") + "\"}");
        return;
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        ListEntry e;
        e.name = fd.cFileName;
        e.full = join_wide(dir, fd.cFileName);
        e.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.size = ((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        e.mod = modtime_iso(fd.ftLastWriteTime);
        entries.push_back(std::move(e));
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    std::sort(entries.begin(), entries.end(), [](const ListEntry& a, const ListEntry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
        int c = _wcsicmp(a.name.c_str(), b.name.c_str());
        if (c != 0) return c < 0;
        return a.name < b.name;
    });
    size_t start = (size_t)std::min<int64_t>(offset, (int64_t)entries.size());
    size_t end = (size_t)std::min<int64_t>((int64_t)start + limit, (int64_t)entries.size());
    std::wstring parent = parent_wide(dir);
    const char* home = std::getenv("USERPROFILE");
    std::string out = "{\"type\":\"file_list_result\",\"requestId\":\"" + json_escape(request_id) +
                      "\",\"path\":\"" + json_escape(path_utf8) + "\",\"parentPath\":\"" +
                      json_escape(utf8_from_wide(parent)) + "\",\"homePath\":\"" +
                      json_escape(home && home[0] ? home : ".") + "\",\"offset\":" +
                      std::to_string(offset) + ",\"size\":" + std::to_string(limit) +
                      ",\"fileMode\":" + std::to_string(entries.size()) + ",\"truncated\":" +
                      (end < entries.size() ? "true" : "false") + ",\"entries\":[";
    for (size_t i = start; i < end; ++i) {
        if (i != start) out += ",";
        const auto& e = entries[i];
        out += "{\"name\":\"" + json_escape(utf8_from_wide(e.name)) + "\",\"path\":\"" +
               json_escape(utf8_from_wide(e.full)) + "\",\"isDir\":" +
               (e.is_dir ? "true" : "false") + ",\"size\":" + std::to_string(e.size) +
               ",\"modTime\":\"" + e.mod + "\"}";
    }
    out += "]}";
    send_text(ws, out);
}

static void send_file_result(Ws* ws, const std::string& type, const tv::JsonVal& root,
                             const std::string& path, bool success, const std::string& error) {
    std::string out = "{\"type\":\"" + type + "\",\"requestId\":\"" +
                      json_escape(root.str("requestId")) + "\",\"path\":\"" +
                      json_escape(path) + "\",\"success\":" + (success ? "true" : "false");
    if (!success) out += ",\"error\":\"" + json_escape(error) + "\"";
    out += "}";
    send_text(ws, out);
}

static void handle_file_mutation(Ws* ws, const tv::JsonVal& root, const std::string& type) {
    std::string path_utf8 = root.str("path");
    if (path_utf8.empty() && (type == "file_create" || type == "file_mkdir")) {
        std::string parent = root.str("parentPath");
        std::string name = root.str("name");
        if (!parent.empty() && !name.empty()) path_utf8 = parent + "\\" + name;
    }
    std::wstring path = wide_from_utf8(path_utf8);
    std::string result_type = "file_create_result";
    if (type == "file_mkdir") result_type = "file_mkdir_result";
    else if (type == "file_delete") result_type = "file_delete_result";
    else if (type == "file_rename" || type == "file_rename_directory") result_type = "file_rename_result";
    bool ok = false;
    std::string error;
    if (path_utf8.empty()) {
        error = "path is required";
    } else if (type == "file_create") {
        ensure_parent_dirs(path);
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) { ok = true; CloseHandle(h); }
        else error = "create failed";
    } else if (type == "file_mkdir") {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path), ec);
        ok = !ec;
        if (!ok) error = ec.message();
    } else if (type == "file_delete") {
        bool recursive = root.boolean("success", false);
        ok = recursive ? remove_tree_wide(path) : (DeleteFileW(path.c_str()) != 0 || RemoveDirectoryW(path.c_str()) != 0);
        if (!ok) error = "delete failed";
    } else {
        std::wstring from = wide_from_utf8(root.str("data"));
        std::wstring to = wide_from_utf8(root.str("filePath"));
        if (from.empty() || to.empty()) error = "source and destination are required";
        else if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) error = "destination already exists";
        else if (MoveFileW(from.c_str(), to.c_str())) ok = true;
        else error = "rename failed";
    }
    send_file_result(ws, result_type, root, path_utf8, ok, error);
}

static void handle_upload_start(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    std::string task = root.str("taskId");
    std::string path_utf8 = root.str("path");
    if (path_utf8.empty()) {
        std::string parent = root.str("parentPath");
        std::string name = root.str("name");
        if (!parent.empty() && !name.empty()) path_utf8 = parent + "\\" + name;
    }
    int64_t size = root.i64("size", -1);
    std::string sha = root.str("sha256");
    bool restart = root.boolean("restart", false);
    if (task.empty()) return;
    if (path_utf8.empty() || size < 0 || !valid_sha256(sha)) {
        send_transfer_error(ws, task, path_utf8, "invalid upload request");
        return;
    }
    std::wstring path = wide_from_utf8(path_utf8);
    ensure_parent_dirs(path);
    std::wstring part = path + L".rdevpart";
    HANDLE h = CreateFileW(part.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        send_transfer_error(ws, task, path_utf8, "cannot open upload partial");
        return;
    }
    if (restart) {
        LARGE_INTEGER zero{};
        SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
    }
    LARGE_INTEGER fsize{};
    GetFileSizeEx(h, &fsize);
    int64_t offset = fsize.QuadPart;
    if (offset > size) {
        LARGE_INTEGER zero{};
        SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
        offset = 0;
    }
    std::string prefix = sha256_file(h, offset);
    if (!prefix.empty()) {
        LARGE_INTEGER pos{};
        pos.QuadPart = offset;
        SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
    } else {
        offset = 0;
    }
    auto up = std::make_shared<Upload>();
    up->id = task;
    up->path_utf8 = path_utf8;
    up->path = path;
    up->part = part;
    up->file = h;
    up->offset = offset;
    up->size = size;
    up->sha256 = sha;
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        rt.uploads[task] = up;
    }
    send_text(ws, "{\"type\":\"file_upload_ready\",\"taskId\":\"" + json_escape(task) +
                  "\",\"path\":\"" + json_escape(path_utf8) + "\",\"offset\":" +
                  std::to_string(offset) + ",\"size\":" + std::to_string(size) +
                  ",\"sha256\":\"" + json_escape(sha) + "\",\"prefixSha256\":\"" +
                  json_escape(prefix) + "\"}");
}

static void handle_upload_chunk(Runtime& rt, Ws* ws, const std::string& task, int64_t offset,
                                const unsigned char* data, size_t len) {
    std::shared_ptr<Upload> up;
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        auto it = rt.uploads.find(task);
        if (it != rt.uploads.end()) up = it->second;
    }
    if (!up || offset != up->offset || offset < 0 || (int64_t)len > up->size - up->offset) {
        {
            std::lock_guard<std::mutex> lock(rt.mu);
            rt.uploads.erase(task);
        }
        send_transfer_error(ws, task, up ? up->path_utf8 : "", "unexpected upload offset");
        return;
    }
    LARGE_INTEGER pos{};
    pos.QuadPart = offset;
    SetFilePointerEx(up->file, pos, nullptr, FILE_BEGIN);
    DWORD written = 0;
    if (!WriteFile(up->file, data, (DWORD)len, &written, nullptr) || written != len) {
        {
            std::lock_guard<std::mutex> lock(rt.mu);
            rt.uploads.erase(task);
        }
        send_transfer_error(ws, task, up->path_utf8, "upload write failed");
        return;
    }
    up->offset += (int64_t)len;
    send_binary_offset(ws, 0x21, task, up->offset, nullptr, 0);
}

static void handle_upload_end(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    std::string task = root.str("taskId");
    std::shared_ptr<Upload> up;
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        auto it = rt.uploads.find(task);
        if (it != rt.uploads.end()) { up = it->second; rt.uploads.erase(it); }
    }
    if (!up) {
        send_transfer_error(ws, task, root.str("path"), "upload not found");
        return;
    }
    LARGE_INTEGER fsize{};
    GetFileSizeEx(up->file, &fsize);
    std::string actual = sha256_file(up->file, up->size);
    if (up->offset != up->size || fsize.QuadPart != up->size || actual.empty() ||
        ieq_lower(actual) != ieq_lower(up->sha256)) {
        CloseHandle(up->file);
        send_transfer_error(ws, task, up->path_utf8, "upload size or SHA-256 mismatch");
        return;
    }
    FlushFileBuffers(up->file);
    CloseHandle(up->file);
    if (!MoveFileExW(up->part.c_str(), up->path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        send_transfer_error(ws, task, up->path_utf8, "upload final rename failed");
        return;
    }
    send_text(ws, "{\"type\":\"file_transfer_end\",\"taskId\":\"" + json_escape(task) +
                  "\",\"path\":\"" + json_escape(up->path_utf8) + "\",\"size\":" +
                  std::to_string(up->size) + ",\"sha256\":\"" + actual + "\",\"success\":true}");
}

static void handle_download_sync(Ws* ws, const std::string& task, const std::string& path_utf8,
                                 int64_t offset, int64_t length, const std::string& expected) {
    if (task.empty() || path_utf8.empty()) return;
    std::wstring path = wide_from_utf8(path_utf8);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        send_transfer_error(ws, task, path_utf8, "open failed");
        return;
    }
    LARGE_INTEGER fsize{};
    if (!GetFileSizeEx(h, &fsize)) {
        CloseHandle(h);
        send_transfer_error(ws, task, path_utf8, "stat failed");
        return;
    }
    int64_t size = fsize.QuadPart;
    if (offset < 0 || offset > size) offset = 0;
    int64_t available = size - offset;
    int64_t read_len = (length > 0 && length < available) ? length : available;
    std::string digest = sha256_file(h, -1);
    if (digest.empty() || (!expected.empty() && valid_sha256(expected) && ieq_lower(expected) != ieq_lower(digest))) {
        CloseHandle(h);
        send_transfer_error(ws, task, path_utf8, "download source SHA-256 changed or unavailable");
        return;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::string mod = "1970-01-01T00:00:00Z";
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) mod = modtime_iso(fad.ftLastWriteTime);
    std::wstring base = path;
    size_t slash = base.find_last_of(L"\\/");
    if (slash != std::wstring::npos) base = base.substr(slash + 1);
    send_text(ws, "{\"type\":\"file_download_start\",\"taskId\":\"" + json_escape(task) +
                  "\",\"path\":\"" + json_escape(path_utf8) + "\",\"name\":\"" +
                  json_escape(utf8_from_wide(base)) + "\",\"size\":" + std::to_string(size) +
                  ",\"sha256\":\"" + digest + "\",\"offset\":" + std::to_string(offset) +
                  ",\"length\":" + std::to_string(read_len) + ",\"modTime\":\"" + mod + "\"}");
    LARGE_INTEGER pos{};
    pos.QuadPart = offset;
    SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
    std::vector<unsigned char> buf(512 * 1024);
    int64_t sent = 0;
    bool ok = true;
    while (sent < read_len) {
        DWORD want = (DWORD)std::min<int64_t>((int64_t)buf.size(), read_len - sent);
        DWORD got = 0;
        if (!ReadFile(h, buf.data(), want, &got, nullptr) || got == 0) { ok = false; break; }
        if (!send_binary_offset(ws, 0x22, task, offset + sent, buf.data(), got)) {
            CloseHandle(h);
            return;
        }
        sent += got;
    }
    CloseHandle(h);
    if (!ok || sent != read_len) {
        send_transfer_error(ws, task, path_utf8, "file changed during download");
        return;
    }
    send_binary_offset(ws, 0x23, task, offset + sent, nullptr, 0);
    send_text(ws, "{\"type\":\"file_transfer_end\",\"taskId\":\"" + json_escape(task) +
                  "\",\"path\":\"" + json_escape(path_utf8) + "\",\"size\":" + std::to_string(size) +
                  ",\"sha256\":\"" + digest + "\",\"offset\":" + std::to_string(offset + sent) +
                  ",\"success\":true}");
}

static void handle_download(Runtime& rt, Ws* ws, const tv::JsonVal& root, bool from_io) {
    std::string task = root.str("taskId");
    std::string path_utf8 = root.str("path");
    std::string expected = root.str("sha256");
    int64_t offset = root.i64("offset", 0);
    int64_t length = root.i64("length", 0);
    if (task.empty() || path_utf8.empty()) return;
    if (from_io) {
        handle_download_sync(ws, task, path_utf8, offset, length, expected);
        return;
    }
    std::lock_guard<std::mutex> lock(rt.mu);
    rt.download_threads.emplace_back([ws, task, path_utf8, offset, length, expected]() {
        handle_download_sync(ws, task, path_utf8, offset, length, expected);
    });
}

static SOCKET connect_local_http(const std::string& addr, std::string& error) {
    std::string host = addr;
    std::string port = "7442";
    auto colon = host.rfind(':');
    if (colon != std::string::npos) {
        port = host.substr(colon + 1);
        host = host.substr(0, colon);
    }
    if (host == "localhost") host = "127.0.0.1";
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &result) != 0) {
        error = "resolve local host failed";
        return INVALID_SOCKET;
    }
    SOCKET sock = INVALID_SOCKET;
    for (addrinfo* p = result; p; p = p->ai_next) {
        sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        if (connect(sock, p->ai_addr, (int)p->ai_addrlen) == 0) break;
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
    freeaddrinfo(result);
    if (sock == INVALID_SOCKET) error = "connect local host failed";
    return sock;
}

static bool send_all_socket(SOCKET sock, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n = send(sock, data + off, (int)std::min<size_t>(len - off, 65536), 0);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && WSAGetLastError() == WSAEINTR) continue;
        return false;
    }
    return true;
}

static bool header_name_eq(const std::string& line, const char* name) {
    size_t n = std::strlen(name);
    return line.size() > n && _strnicmp(line.c_str(), name, n) == 0 && line[n] == ':';
}

static std::string rewrite_local_request(const std::string& raw_header, size_t header_len,
                                         const std::string& addr, const std::string& key) {
    std::vector<std::string> lines;
    size_t pos = 0;
    bool has_origin = false;
    while (pos < header_len) {
        size_t eol = raw_header.find("\r\n", pos);
        if (eol == std::string::npos || eol > header_len) eol = header_len;
        std::string line = raw_header.substr(pos, eol - pos);
        if (!line.empty()) {
            if (!lines.empty() && header_name_eq(line, "Origin")) has_origin = true;
            bool skip = header_name_eq(line, "Host") || header_name_eq(line, "Origin") ||
                        header_name_eq(line, "X-Forwarded-For") || header_name_eq(line, "X-TailRemote-Local") ||
                        header_name_eq(line, "X-RDev-Tunnel") ||
                        header_name_eq(line, "X-RDev-Token") || header_name_eq(line, "Authorization") ||
                        header_name_eq(line, "Cookie");
            if (!skip) lines.push_back(line);
        }
        pos = eol + 2;
    }
    std::string out;
    if (!lines.empty()) {
        out += lines[0] + "\r\n";
        for (size_t i = 1; i < lines.size(); ++i) out += lines[i] + "\r\n";
    }
    out += "Host: " + addr + "\r\n";
    if (has_origin) out += "Origin: http://" + addr + "\r\n";
    if (!key.empty()) {
        out += "X-TailRemote-Local: " + key + "\r\n";
        out += "X-RDev-Tunnel: 1\r\n";
    }
    out += "\r\n";
    return out;
}

struct Tunnel;
struct TunnelStream {
    Tunnel* tunnel = nullptr;
    uint64_t id = 0;
    SOCKET sock = INVALID_SOCKET;
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::vector<unsigned char>> queue;
    bool closed = false;
};

struct Tunnel {
    Runtime* rt = nullptr;
    Ws ws;
    uint64_t quic = 0;
    std::string device_id;
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::condition_variable done_cv;
    int active = 0;
    std::vector<std::shared_ptr<TunnelStream>> streams;

    void send_frame(uint8_t type, uint64_t id, const void* data, size_t len) {
        std::string frame(9 + len, '\0');
        frame[0] = (char)type;
        for (int i = 0; i < 8; ++i) frame[1 + i] = (char)(id >> (56 - i * 8));
        if (len) std::memcpy(frame.data() + 9, data, len);
        if (quic) nx_quic_write(quic, frame.data(), frame.size());
        else (void)ws.send(frame.data(), frame.size(), true);
    }
    std::shared_ptr<TunnelStream> find_stream(uint64_t id) {
        for (auto& s : streams) if (s->id == id) return s;
        return nullptr;
    }
    void start_stream(uint64_t id) {
        auto s = std::make_shared<TunnelStream>();
        s->tunnel = this;
        s->id = id;
        {
            std::lock_guard<std::mutex> lock(mu);
            streams.push_back(s);
            active++;
        }
        std::thread([s]() { tunnel_stream_thread(s); }).detach();
    }
    void enqueue(uint64_t id, const unsigned char* data, size_t len) {
        if (!len) return;
        std::shared_ptr<TunnelStream> s;
        {
            std::lock_guard<std::mutex> lock(mu);
            s = find_stream(id);
        }
        if (!s) return;
        std::lock_guard<std::mutex> lock(s->mu);
        if (s->closed) return;
        s->queue.emplace_back(data, data + len);
        s->cv.notify_one();
    }
    void close_stream(uint64_t id) {
        std::shared_ptr<TunnelStream> s;
        {
            std::lock_guard<std::mutex> lock(mu);
            s = find_stream(id);
        }
        if (!s) return;
        std::lock_guard<std::mutex> lock(s->mu);
        s->closed = true;
        if (s->sock != INVALID_SOCKET) ::shutdown(s->sock, SD_BOTH);
        s->cv.notify_all();
    }
    void shutdown() {
        stop.store(true);
        {
            std::lock_guard<std::mutex> lock(mu);
            for (auto& s : streams) {
                std::lock_guard<std::mutex> sl(s->mu);
                s->closed = true;
                if (s->sock != INVALID_SOCKET) ::shutdown(s->sock, SD_BOTH);
                s->cv.notify_all();
            }
        }
        std::unique_lock<std::mutex> lock(mu);
        done_cv.wait(lock, [this]{ return active == 0; });
        if (quic) nx_quic_close(quic);
        else ws.close();
    }
    static void tunnel_stream_thread(std::shared_ptr<TunnelStream> s) {
        Tunnel* t = s->tunnel;
        std::string raw;
        size_t header_end = 0;
        std::string leftover;
        bool have_header = false;
        for (;;) {
            std::vector<unsigned char> chunk;
            {
                std::unique_lock<std::mutex> lock(s->mu);
                s->cv.wait(lock, [&]{ return s->closed || !s->queue.empty(); });
                if (s->closed) break;
                chunk = std::move(s->queue.front());
                s->queue.pop_front();
            }
            raw.append((const char*)chunk.data(), chunk.size());
            auto pos = raw.find("\r\n\r\n");
            if (pos != std::string::npos) {
                header_end = pos + 4;
                leftover = raw.substr(header_end);
                raw.resize(header_end);
                have_header = true;
                break;
            }
            if (raw.size() > 128 * 1024) break;
        }
        std::string error;
        SOCKET sock = INVALID_SOCKET;
        if (have_header) {
            std::string request = rewrite_local_request(raw, raw.size(), t->rt->local_addr, t->rt->local_key);
            request += leftover;
            sock = connect_local_http(t->rt->local_addr, error);
            if (sock != INVALID_SOCKET) {
                {
                    std::lock_guard<std::mutex> lock(s->mu);
                    s->sock = sock;
                    if (s->closed) { ::shutdown(sock, SD_BOTH); }
                }
                if (!send_all_socket(sock, request.data(), request.size())) {
                    closesocket(sock);
                    sock = INVALID_SOCKET;
                }
            }
        }
        if (sock == INVALID_SOCKET) {
            t->send_frame(3, s->id, nullptr, 0);
        } else {
            std::thread reader([s, sock, t]() {
                std::vector<char> buf(32768);
                for (;;) {
                    int n = recv(sock, buf.data(), (int)buf.size(), 0);
                    if (n > 0) {
                        t->send_frame(2, s->id, buf.data(), (size_t)n);
                        continue;
                    }
                    if (n < 0 && WSAGetLastError() == WSAEINTR) continue;
                    break;
                }
                {
                    std::lock_guard<std::mutex> lock(s->mu);
                    s->closed = true;
                    s->cv.notify_all();
                }
                t->send_frame(3, s->id, nullptr, 0);
            });
            for (;;) {
                std::vector<unsigned char> chunk;
                {
                    std::unique_lock<std::mutex> lock(s->mu);
                    s->cv.wait(lock, [&]{ return s->closed || !s->queue.empty(); });
                    if (s->closed) break;
                    chunk = std::move(s->queue.front());
                    s->queue.pop_front();
                }
                if (!send_all_socket(sock, (const char*)chunk.data(), chunk.size())) break;
            }
            {
                std::lock_guard<std::mutex> lock(s->mu);
                s->closed = true;
                ::shutdown(sock, SD_BOTH);
            }
            reader.join();
            closesocket(sock);
            t->send_frame(3, s->id, nullptr, 0);
        }
        {
            std::lock_guard<std::mutex> lock(t->mu);
            t->active--;
            t->done_cv.notify_all();
        }
    }
};

static void runtime_cleanup(Runtime& rt) {
    std::vector<std::shared_ptr<ForwardF>> fs;
    std::vector<std::shared_ptr<ListenerF>> ls;
    {
        std::unique_lock<std::mutex> lock(rt.mu);
        rt.active_ws = nullptr;
        for (auto& entry : rt.terminals) {
            entry.second->closing.store(true);
            if (entry.second->proc) TerminateProcess(entry.second->proc, 1);
        }
        rt.cv.wait(lock, [&]{ return rt.terminals.empty(); });
        for (auto& entry : rt.uploads) {
            if (entry.second->file != INVALID_HANDLE_VALUE) CloseHandle(entry.second->file);
        }
        rt.uploads.clear();
        for (auto& entry : rt.forwards) {
            entry.second->closed = true;
            if (entry.second->sock != INVALID_SOCKET) ::shutdown(entry.second->sock, SD_BOTH);
            fs.push_back(entry.second);
        }
        for (auto& entry : rt.listeners) {
            entry.second->closed = true;
            if (entry.second->sock != INVALID_SOCKET) {
                ::shutdown(entry.second->sock, SD_BOTH);
                closesocket(entry.second->sock);
                entry.second->sock = INVALID_SOCKET;
            }
            ls.push_back(entry.second);
        }
    }
    for (auto& t : rt.download_threads) {
        if (t.joinable()) t.join();
    }
    rt.download_threads.clear();
    for (auto& t : rt.update_threads) {
        if (t.joinable()) t.join();
    }
    rt.update_threads.clear();
    for (auto& f : fs) {
        if (f->thread_started && f->thread.joinable()) f->thread.join();
        if (f->sock != INVALID_SOCKET) { closesocket(f->sock); f->sock = INVALID_SOCKET; }
    }
    for (auto& l : ls) {
        if (l->thread_started && l->thread.joinable()) l->thread.join();
    }
    std::lock_guard<std::mutex> lock(rt.mu);
    rt.forwards.clear();
    rt.listeners.clear();
}

static int64_t unix_ms_now() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

static void send_host_profile(Runtime& rt, Ws* ws) {
    char* message = nx_telemetry_profile(rt.telemetry_collector);
    if (!message) return;
    send_text(ws, message);
    nx_telemetry_free(message);
}

static void telemetry_inspect(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    const std::string action = root.str("inspectAction");
    const std::string request_id = root.str("requestId");
    if (action == "profile") send_host_profile(rt, ws);
    char* message = nx_telemetry_inspect(rt.telemetry_collector, action.c_str(),
                                         root.i32("inspectPid", 0), request_id.c_str());
    if (!message) return;
    send_text(ws, message);
    nx_telemetry_free(message);
}

static SOCKET dial_tcp(const std::string& host, int port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    std::string port_s = std::to_string(port);
    if (getaddrinfo(host.c_str(), port_s.c_str(), &hints, &res) != 0) return INVALID_SOCKET;
    SOCKET out = INVALID_SOCKET;
    for (addrinfo* p = res; p; p = p->ai_next) {
        SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nonblock = 1;
        ioctlsocket(s, FIONBIO, &nonblock);
        int rc = connect(s, p->ai_addr, (int)p->ai_addrlen);
        if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{5, 0};
            if (select(0, nullptr, &wfds, nullptr, &tv) > 0) {
                int err = 0;
                int elen = sizeof(err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &elen) == 0 && err == 0) rc = 0;
            }
        }
        if (rc == 0) {
            nonblock = 0;
            ioctlsocket(s, FIONBIO, &nonblock);
            out = s;
            break;
        }
        closesocket(s);
    }
    freeaddrinfo(res);
    return out;
}

static void forward_reader_thread(Runtime* rt, Ws* ws, std::shared_ptr<ForwardF> f) {
    std::vector<char> buf(32768);
    for (;;) {
        int n = recv(f->sock, buf.data(), (int)buf.size(), 0);
        if (n > 0) {
            send_binary(ws, 0x03, f->id, buf.data(), (size_t)n);
            continue;
        }
        if (n < 0 && WSAGetLastError() == WSAEINTR) continue;
        break;
    }
    send_text(ws, "{\"type\":\"tcp_close\",\"forwardId\":\"" + json_escape(f->id) + "\"}");
    {
        std::lock_guard<std::mutex> lock(rt->mu);
        f->closed = true;
        if (f->sock != INVALID_SOCKET) {
            closesocket(f->sock);
            f->sock = INVALID_SOCKET;
        }
    }
}

static void forward_begin_reader(Runtime& rt, Ws* ws, std::shared_ptr<ForwardF> f) {
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        if (f->started || f->closed || f->sock == INVALID_SOCKET) return;
        f->started = true;
        f->thread_started = true;
        f->thread = std::thread([&rt, ws, f]() { forward_reader_thread(&rt, ws, f); });
    }
}

static void send_tcp_fail(Ws* ws, const std::string& id, const std::string& error) {
    send_text(ws, "{\"type\":\"tcp_fail\",\"forwardId\":\"" + json_escape(id) +
                  "\",\"error\":\"" + json_escape(error) + "\"}");
}

static void handle_tcp_connect(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    std::string id = root.str("forwardId");
    std::string host = root.str("host");
    int port = root.i32("port", 0);
    if (id.empty() || host.empty() || port <= 0 || port > 65535) return;
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        if (rt.forwards.count(id)) { send_tcp_fail(ws, id, "duplicate forward"); return; }
    }
    SOCKET s = dial_tcp(host, port);
    if (s == INVALID_SOCKET) { send_tcp_fail(ws, id, "tcp connect failed"); return; }
    auto f = std::make_shared<ForwardF>();
    f->id = id;
    f->sock = s;
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        rt.forwards[id] = f;
    }
    send_text(ws, "{\"type\":\"tcp_open\",\"forwardId\":\"" + json_escape(id) + "\"}");
    forward_begin_reader(rt, ws, f);
}

static void listener_accept_thread(Runtime* rt, Ws* ws, std::shared_ptr<ListenerF> l) {
    static std::atomic<uint64_t> seq{0};
    for (;;) {
        sockaddr_storage ss{};
        int slen = sizeof(ss);
        SOCKET s = accept(l->sock, (sockaddr*)&ss, &slen);
        if (s == INVALID_SOCKET) {
            if (WSAGetLastError() == WSAEINTR) continue;
            break;
        }
        std::string source = "0.0.0.0:0";
        char ip[128] = {0};
        int port = 0;
        if (ss.ss_family == AF_INET) {
            sockaddr_in* s4 = (sockaddr_in*)&ss;
            inet_ntop(AF_INET, &s4->sin_addr, ip, sizeof(ip));
            port = ntohs(s4->sin_port);
        } else if (ss.ss_family == AF_INET6) {
            sockaddr_in6* s6 = (sockaddr_in6*)&ss;
            inet_ntop(AF_INET6, &s6->sin6_addr, ip, sizeof(ip));
            port = ntohs(s6->sin6_port);
        }
        if (ip[0]) source = std::string(ip) + ":" + std::to_string(port);
        std::string fid = "cf-" + std::to_string(GetTickCount64()) + "-" + std::to_string(seq.fetch_add(1));
        auto f = std::make_shared<ForwardF>();
        f->id = fid;
        f->sock = s;
        {
            std::lock_guard<std::mutex> lock(rt->mu);
            rt->forwards[fid] = f;
        }
        send_text(ws, "{\"type\":\"tcp_accept\",\"listenId\":\"" + json_escape(l->id) +
                      "\",\"forwardId\":\"" + json_escape(fid) + "\",\"sourceAddr\":\"" +
                      json_escape(source) + "\"}");
    }
}

static void handle_tcp_listen(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    std::string id = root.str("listenId");
    std::string host = root.str("host");
    int port = root.i32("port", 0);
    if (id.empty()) return;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* res = nullptr;
    std::string port_s = std::to_string(port > 0 ? port : 0);
    std::string bind_host = host == "localhost" ? "127.0.0.1" : host;
    if (host == "localhost") hints.ai_family = AF_INET;
    if (getaddrinfo(bind_host.empty() ? nullptr : bind_host.c_str(), port_s.c_str(), &hints, &res) != 0) {
        send_text(ws, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"" + json_escape(id) + "\",\"error\":\"bind failed\"}");
        return;
    }
    SOCKET s = INVALID_SOCKET;
    for (addrinfo* p = res; p; p = p->ai_next) {
        s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        BOOL yes = TRUE;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char*)&yes, sizeof(yes));
        if (bind(s, p->ai_addr, (int)p->ai_addrlen) == 0 && listen(s, 16) == 0) break;
        closesocket(s);
        s = INVALID_SOCKET;
    }
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        send_text(ws, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"" + json_escape(id) + "\",\"error\":\"bind failed\"}");
        return;
    }
    sockaddr_storage ss{};
    int slen = sizeof(ss);
    getsockname(s, (sockaddr*)&ss, &slen);
    int bound = 0;
    if (ss.ss_family == AF_INET) bound = ntohs(((sockaddr_in*)&ss)->sin_port);
    else if (ss.ss_family == AF_INET6) bound = ntohs(((sockaddr_in6*)&ss)->sin6_port);
    freeaddrinfo(res);
    auto l = std::make_shared<ListenerF>();
    l->id = id;
    l->sock = s;
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        rt.listeners[id] = l;
    }
    send_text(ws, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"" + json_escape(id) +
                  "\",\"port\":" + std::to_string(bound) + "}");
    l->thread_started = true;
    l->thread = std::thread([&rt, ws, l]() { listener_accept_thread(&rt, ws, l); });
}

static void handle_tcp_open(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    std::string id = root.str("forwardId");
    std::shared_ptr<ForwardF> f;
    {
        std::lock_guard<std::mutex> lock(rt.mu);
        auto it = rt.forwards.find(id);
        if (it != rt.forwards.end()) f = it->second;
    }
    if (f) forward_begin_reader(rt, ws, f);
}

static void handle_tcp_close(Runtime& rt, const tv::JsonVal& root) {
    std::string listen_id = root.str("listenId");
    if (!listen_id.empty()) {
        std::lock_guard<std::mutex> lock(rt.mu);
        auto it = rt.listeners.find(listen_id);
        if (it != rt.listeners.end()) {
            it->second->closed = true;
            if (it->second->sock != INVALID_SOCKET) {
                ::shutdown(it->second->sock, SD_BOTH);
                closesocket(it->second->sock);
                it->second->sock = INVALID_SOCKET;
            }
        }
        return;
    }
    std::string id = root.str("forwardId");
    std::lock_guard<std::mutex> lock(rt.mu);
    auto it = rt.forwards.find(id);
    if (it != rt.forwards.end()) {
        it->second->closed = true;
        if (it->second->sock != INVALID_SOCKET) ::shutdown(it->second->sock, SD_BOTH);
    }
}

static void handle_tcp_data(Runtime& rt, const std::string& id, const unsigned char* data, size_t len) {
    std::lock_guard<std::mutex> lock(rt.mu);
    auto it = rt.forwards.find(id);
    if (it == rt.forwards.end() || it->second->sock == INVALID_SOCKET) return;
    size_t off = 0;
    while (off < len) {
        int n = send(it->second->sock, (const char*)data + off, (int)std::min<size_t>(len - off, 65536), 0);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && WSAGetLastError() == WSAEINTR) continue;
        break;
    }
}

static bool win_http_get(const std::string& url, std::string& out, long& status) {
    std::wstring wurl = wide_from_utf8(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[4096] = {0};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4095;
    if (!WinHttpCrackUrl(wurl.c_str(), (DWORD)wurl.size(), 0, &uc)) return false;
    HINTERNET session = WinHttpOpen(L"rdev-native-updater", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    if (!connect) { WinHttpCloseHandle(session); return false; }
    DWORD flags = uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    bool ok = request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
              WinHttpReceiveResponse(request, nullptr);
    status = 0;
    if (ok) {
        DWORD slen = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
    }
    if (ok && status >= 200 && status < 300) {
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request, &avail)) { ok = false; break; }
            if (avail == 0) break;
            std::vector<char> buf(avail);
            DWORD got = 0;
            if (!WinHttpReadData(request, buf.data(), avail, &got) || got == 0) { ok = false; break; }
            out.append(buf.data(), got);
            if (out.size() > 256ULL * 1024 * 1024) { ok = false; break; }
        }
    } else {
        ok = false;
    }
    if (request) WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

static std::string win_update_base(const std::string& override_url, const std::string& server) {
    std::string src = select_http_or_ws_base(override_url.empty() ? server : override_url);
    if (src.empty()) return {};
    std::string rest, scheme;
    if (src.rfind("wss://", 0) == 0) { rest = src.substr(6); scheme = "https://"; }
    else if (src.rfind("ws://", 0) == 0) { rest = src.substr(5); scheme = "http://"; }
    else if (src.rfind("https://", 0) == 0) { rest = src.substr(8); scheme = "https://"; }
    else if (src.rfind("http://", 0) == 0) { rest = src.substr(7); scheme = "http://"; }
    else return {};
    size_t slash = rest.find_first_of("/?");
    if (slash != std::string::npos) rest = rest.substr(0, slash);
    return rest.empty() ? std::string() : scheme + rest;
}

static void win_version_parts(const std::string& version, int out[3]) {
    out[0] = out[1] = out[2] = 0;
    size_t i = 0;
    while (i < version.size() && (version[i] < '0' || version[i] > '9')) i++;
    sscanf(version.c_str() + i, "%d.%d.%d", &out[0], &out[1], &out[2]);
}

static bool win_version_newer(const std::string& latest, const std::string& current) {
    int a[3], b[3];
    win_version_parts(latest, a);
    win_version_parts(current, b);
    for (int i = 0; i < 3; ++i) if (a[i] != b[i]) return a[i] > b[i];
    return false;
}

static void send_update_result(Ws* ws, const std::string& request_id, const std::string& status,
                               const std::string& target, const std::string& message,
                               const std::string& flavor = "") {
    std::string flavor_field = flavor.empty() ? "" : (",\"targetFlavor\":\"" + json_escape(flavor) + "\"");
    send_text(ws, "{\"type\":\"client_update_result\",\"requestId\":\"" + json_escape(request_id) +
                  "\",\"clientUpdateResult\":{\"status\":\"" + json_escape(status) +
                  "\",\"currentVersion\":\"" + std::string(TAILREMOTE_VERSION) +
                  "\",\"targetVersion\":\"" + json_escape(target) + "\"" + flavor_field +
                  ",\"message\":\"" + json_escape(message) + "\"}}");
}

static bool win_preflight_binary(const std::wstring& bin_path, std::string& err_out) {
    std::wstring cmd = L"\"" + bin_path + L"\" --version";
    std::wstring work_dir = parent_wide(bin_path);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi)) {
        err_out = "pre-flight spawn failed (err " + std::to_string(GetLastError()) + ")";
        return false;
    }
    DWORD wait_rc = WaitForSingleObject(pi.hProcess, 10000);
    DWORD exit_code = 1;
    if (wait_rc == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    } else {
        TerminateProcess(pi.hProcess, 1);
        err_out = "pre-flight check timed out";
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (wait_rc == WAIT_OBJECT_0 && exit_code == 0) return true;
    if (err_out.empty()) err_out = "pre-flight failed (exit " + std::to_string(exit_code) + ")";
    return false;
}

static std::wstring win_resolve_install_exe(const std::string& flavor) {
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return {};
    std::wstring cur = exe;
    std::wstring lower = cur;
    for (wchar_t& c : lower) c = towlower(c);
    if (lower.find(L"\\rdev-run-") != std::wstring::npos || lower.find(L"\\rdev-run.") != std::wstring::npos) {
        wchar_t local[MAX_PATH] = {0};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::wstring dir = std::wstring(local) + L"\\rdev";
            CreateDirectoryW(dir.c_str(), nullptr);
            dir += L"\\runtime";
            CreateDirectoryW(dir.c_str(), nullptr);
            std::string name = flavor.empty() ? "rdev-client.exe" : ("rdev-" + flavor + ".exe");
            return dir + L"\\" + wide_from_utf8(name);
        }
    }
    return cur;
}

static bool win_replace_exe_at(const std::wstring& target, const std::string& data) {
    std::wstring tmp = target + L".rdev-new";
    std::wstring old = target + L".old";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    size_t off = 0;
    while (off < data.size()) {
        DWORD wrote = 0;
        DWORD want = (DWORD)std::min<size_t>(data.size() - off, 1 << 20);
        if (!WriteFile(h, data.data() + off, want, &wrote, nullptr) || wrote == 0) { ok = false; break; }
        off += wrote;
    }
    if (ok) FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileW(old.c_str());
        if (!MoveFileExW(target.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp.c_str());
            return false;
        }
        if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(old.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
            DeleteFileW(tmp.c_str());
            return false;
        }
        return true;
    }
    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

static std::wstring quote_win_arg(const std::string& s) {
    std::wstring w = wide_from_utf8(s);
    std::wstring out = L"\"";
    for (wchar_t c : w) {
        if (c == L'"') out += L"\\\"";
        else out.push_back(c);
    }
    out += L"\"";
    return out;
}

static void win_restart_self(const std::wstring& target_exe, const Runtime& rt, bool flavor_switch) {
    std::wstring cmdline;
    if (flavor_switch && !rt.server.empty()) {
        cmdline = L"\"" + target_exe + L"\" --server " + quote_win_arg(rt.server);
        if (!rt.client_id.empty()) cmdline += L" --id " + quote_win_arg(rt.client_id);
        if (!rt.password.empty()) cmdline += L" --password " + quote_win_arg(rt.password);
        if (!rt.display_name.empty()) cmdline += L" --display-name " + quote_win_arg(rt.display_name);
        if (!rt.shell.empty()) cmdline += L" --shell " + quote_win_arg(rt.shell);
    } else {
        cmdline = GetCommandLineW();
    }
    std::wstring mutable_cmd = cmdline;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    ExitProcess(0);
}

static bool win_extract_rust_zip_and_replace(const std::string& asset, const std::string& zip_data,
                                             const std::wstring& target_exe, std::string& err_out) {
    wchar_t temp_root[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, temp_root)) return false;
    std::wstring stage = std::wstring(temp_root) + L"rdev-switch-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    if (!CreateDirectoryW(stage.c_str(), nullptr)) return false;
    auto cleanup = [&]() {
        std::wstring rm_cmd = L"cmd.exe /c rmdir /s /q \"" + stage + L"\"";
        STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, rm_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        }
    };
    std::wstring zip_path = stage + L"\\pkg.zip";
    {
        HANDLE h = CreateFileW(zip_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) { cleanup(); return false; }
        size_t off = 0; bool ok = true;
        while (off < zip_data.size()) {
            DWORD wrote = 0;
            DWORD want = (DWORD)std::min<size_t>(zip_data.size() - off, 1 << 20);
            if (!WriteFile(h, zip_data.data() + off, want, &wrote, nullptr) || wrote == 0) { ok = false; break; }
            off += wrote;
        }
        CloseHandle(h);
        if (!ok) { cleanup(); return false; }
    }
    std::wstring tar_cmd = L"tar.exe -xf \"" + zip_path + L"\" -C \"" + stage + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    DWORD exit_code = 1;
    if (CreateProcessW(nullptr, tar_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 60000);
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    if (exit_code != 0) {
        std::wstring ps_cmd = L"powershell.exe -NoProfile -NonInteractive -Command \"Expand-Archive -LiteralPath '" + zip_path + L"' -DestinationPath '" + stage + L"' -Force\"";
        STARTUPINFOW psi{}; psi.cb = sizeof(psi); PROCESS_INFORMATION ppi{};
        if (CreateProcessW(nullptr, ps_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &psi, &ppi)) {
            WaitForSingleObject(ppi.hProcess, 60000);
            GetExitCodeProcess(ppi.hProcess, &exit_code);
            CloseHandle(ppi.hThread); CloseHandle(ppi.hProcess);
        }
    }
    if (exit_code != 0) { err_out = "zip extraction failed"; cleanup(); return false; }

    std::string pkg_name = asset;
    if (pkg_name.size() > 4 && pkg_name.substr(pkg_name.size() - 4) == ".zip") {
        pkg_name.resize(pkg_name.size() - 4);
    }
    std::wstring wpkg(pkg_name.begin(), pkg_name.end());
    std::wstring pkg_dir = stage + L"\\" + wpkg;
    std::wstring bin_path = pkg_dir + L"\\rdev-client-rs.exe";

    if (!win_preflight_binary(bin_path, err_out)) {
        cleanup();
        return false;
    }

    std::wstring exe_dir = parent_wide(target_exe);
    WIN32_FIND_DATAW fd{};
    HANDLE hf = FindFirstFileW((pkg_dir + L"\\*.dll").c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                std::wstring src = pkg_dir + L"\\" + fd.cFileName;
                std::wstring dst = exe_dir + L"\\" + fd.cFileName;
                CopyFileW(src.c_str(), dst.c_str(), FALSE);
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }

    HANDLE hb = CreateFileW(bin_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hb == INVALID_HANDLE_VALUE) { cleanup(); return false; }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(hb, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (256LL << 20)) {
        CloseHandle(hb); cleanup(); return false;
    }
    std::string bin_bytes((size_t)sz.QuadPart, '\0');
    size_t off = 0; bool ok = true;
    while (off < bin_bytes.size()) {
        DWORD got = 0;
        DWORD want = (DWORD)std::min<size_t>(bin_bytes.size() - off, 1 << 20);
        if (!ReadFile(hb, bin_bytes.data() + off, want, &got, nullptr) || got == 0) { ok = false; break; }
        off += got;
    }
    CloseHandle(hb);
    cleanup();
    return ok && win_replace_exe_at(target_exe, bin_bytes);
}

static bool win_preflight_raw_exe(const std::string& data, std::string& err_out) {
    wchar_t temp_root[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, temp_root)) return true;
    std::wstring path = std::wstring(temp_root) + L"rdev-pf-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L".exe";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;
    size_t off = 0;
    while (off < data.size()) {
        DWORD wrote = 0;
        DWORD want = (DWORD)std::min<size_t>(data.size() - off, 1 << 20);
        if (!WriteFile(h, data.data() + off, want, &wrote, nullptr) || wrote == 0) break;
        off += wrote;
    }
    CloseHandle(h);
    bool ok = win_preflight_binary(path, err_out);
    DeleteFileW(path.c_str());
    return ok;
}

static void perform_client_update(Runtime& rt, Ws* ws, const std::string& request_id,
                                  const std::string& target, const std::string& raw_flavor,
                                  const std::string& server_url) {
    std::string base = win_update_base(server_url, rt.server);
    if (base.empty()) { send_update_result(ws, request_id, "error", target, "missing update server URL", raw_flavor); return; }
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    std::string arch = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "arm64" :
                       (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "amd64" : "386");
    std::string fl = raw_flavor;
    for (char& c : fl) c = (char)std::tolower((unsigned char)c);
    std::string flavor;
    if (fl.empty() || fl == "nx" || fl == "native" || fl == "tailremote") flavor = "nx";
    else if (fl == "go" || fl == "client") flavor = "go";
    else if (fl == "rust" || fl == "rs") flavor = "rust";
    else { send_update_result(ws, request_id, "unsupported", target, "unsupported client flavor: " + raw_flavor, raw_flavor); return; }

    bool flavor_switch = (flavor != "nx");
    bool is_archive = false;
    std::string asset;
    if (flavor == "go") {
        asset = "rdev-client-windows-" + arch + ".exe";
    } else if (flavor == "rust") {
        if (arch != "amd64" && arch != "arm64") {
            send_update_result(ws, request_id, "unsupported", target, "Rust client is not published for windows/" + arch, flavor);
            return;
        }
        asset = "rdev-client-rs-windows-" + arch + ".zip";
        is_archive = true;
    } else {
        asset = "rdev-native-windows-" + arch + ".exe";
    }

    std::string tag = target;
    if (tag.empty() || tag == "latest") {
        std::string body;
        long status = 0;
        if (!win_http_get(base + "/api/release/latest?asset=" + asset, body, status)) {
            send_update_result(ws, request_id, "error", tag, "release lookup failed: HTTP " + std::to_string(status), flavor);
            return;
        }
        auto doc = tv::JsonDoc::parse(body);
        if (!doc) { send_update_result(ws, request_id, "error", tag, "release lookup returned empty tag", flavor); return; }
        tag = doc.root().str("tag");
        if (tag.empty()) { send_update_result(ws, request_id, "error", tag, "release lookup returned empty tag", flavor); return; }
    }
    if (!flavor_switch && !win_version_newer(tag, TAILREMOTE_VERSION)) {
        send_update_result(ws, request_id, "up_to_date", tag, "already on latest version", flavor);
        return;
    }
    std::string data, sig_body;
    long status = 0;
    if (!win_http_get(base + "/download-release-proxy?asset=" + asset + "&tag=" + tag, data, status) || data.empty()) {
        send_update_result(ws, request_id, "error", tag, "download failed: HTTP " + std::to_string(status), flavor);
        return;
    }
    if (!win_http_get(base + "/download-release-proxy?asset=" + asset + ".sig&tag=" + tag, sig_body, status) || sig_body.empty()) {
        send_update_result(ws, request_id, "error", tag, "signature download failed", flavor);
        return;
    }
    auto b64 = [](const std::string& in, std::string& out) {
        int val = 0, bits = -8;
        out.clear();
        for (unsigned char c : in) {
            int v = -1;
            if (c >= 'A' && c <= 'Z') v = c - 'A';
            else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
            else if (c >= '0' && c <= '9') v = c - '0' + 52;
            else if (c == '+' ) v = 62;
            else if (c == '/') v = 63;
            else if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
            else return false;
            val = (val << 6) | v;
            bits += 6;
            if (bits >= 0) { out.push_back((char)((val >> bits) & 0xFF)); bits -= 8; }
        }
        return true;
    };
    std::string pub, sig;
    const char* pub_env = std::getenv("RDEV_UPDATE_PUBLIC_KEY");
    const char* pub_b64 = pub_env && pub_env[0] ? pub_env : "Pa4+y7+NfEePgrARhyqEUxQleTgClgUpelbvcoi77Qk=";
    if (!b64(pub_b64, pub) || pub.size() != 32 ||
        !b64(sig_body, sig) || sig.size() != 64 ||
        ed25519_verify((const unsigned char*)sig.data(), (const unsigned char*)data.data(),
                       data.size(), (const unsigned char*)pub.data()) != 1) {
        send_update_result(ws, request_id, "error", tag, "signature verification failed", flavor);
        return;
    }
    std::wstring target_exe = win_resolve_install_exe(flavor);
    if (target_exe.empty()) {
        send_update_result(ws, request_id, "error", tag, "failed to resolve executable path", flavor);
        return;
    }
    std::string pf_err;
    bool replaced = false;
    if (is_archive) {
        replaced = win_extract_rust_zip_and_replace(asset, data, target_exe, pf_err);
    } else if (win_preflight_raw_exe(data, pf_err)) {
        replaced = win_replace_exe_at(target_exe, data);
    }
    if (!replaced) {
        send_update_result(ws, request_id, "error", tag,
                           pf_err.empty() ? "failed to replace executable" : pf_err, flavor);
        return;
    }
    std::string ok_msg = flavor_switch ? ("switched client to " + flavor + " (" + tag + "), restarting")
                                       : "update applied, restarting client";
    send_update_result(ws, request_id, "updating", tag, ok_msg, flavor);
    Sleep(500);
    win_restart_self(target_exe, rt, flavor_switch);
}

static void handle_client_update(Runtime& rt, Ws* ws, const tv::JsonVal& root) {
    std::string request_id = root.str("requestId");
    std::string target = root.str("updateTarget");
    std::string flavor = root.str("updateFlavor");
    std::string server_url = root.str("updateServerUrl");
    std::lock_guard<std::mutex> lock(rt.mu);
    rt.update_threads.emplace_back([&rt, ws, request_id, target, flavor, server_url]() {
        perform_client_update(rt, ws, request_id, target, flavor, server_url);
    });
}

static void handle_binary(Runtime& rt, Ws* ws, const std::string& raw) {
    if (raw.size() < 2) return;
    uint8_t type = (uint8_t)raw[0];
    size_t idlen = (uint8_t)raw[1];
    if (raw.size() < 2 + idlen) return;
    std::string id = raw.substr(2, idlen);
    const unsigned char* payload = (const unsigned char*)raw.data() + 2 + idlen;
    size_t len = raw.size() - 2 - idlen;
    if (type == 0x01) {
        terminal_input(rt, id, payload, len);
    } else if (type == 0x20) {
        if (len < 8) return;
        uint64_t off = 0;
        for (int i = 0; i < 8; ++i) off = (off << 8) | payload[i];
        handle_upload_chunk(rt, ws, id, (int64_t)off, payload + 8, len - 8);
    } else if (type == 0x24) {
        std::lock_guard<std::mutex> lock(rt.mu);
        auto it = rt.uploads.find(id);
        if (it != rt.uploads.end()) {
            if (it->second->file != INVALID_HANDLE_VALUE) CloseHandle(it->second->file);
            rt.uploads.erase(it);
        }
    } else if (type == 0x03) {
        handle_tcp_data(rt, id, payload, len);
    }
}

static void handle_control_text(Runtime& rt, Ws* ws, const std::string& text, bool from_io = false) {
    auto doc = tv::JsonDoc::parse(text);
    if (!doc) return;
    auto root = doc.root();
    std::string type = root.str("type");
    if (type == "new_session") {
        start_terminal(rt, ws, root);
    } else if (type == "resize") {
        terminal_resize(rt, root.str("sessionId"), (int)root.i64("rows", 24), (int)root.i64("cols", 80));
    } else if (type == "close") {
        terminal_close(rt, root.str("sessionId"));
    } else if (type == "stdin_close") {
        terminal_stdin_close(rt, root.str("sessionId"));
    } else if (type == "file_list") {
        handle_file_list(ws, root);
    } else if (type == "file_create" || type == "file_mkdir" || type == "file_delete" ||
               type == "file_rename" || type == "file_rename_directory") {
        handle_file_mutation(ws, root, type);
    } else if (type == "file_upload_start") {
        handle_upload_start(rt, ws, root);
    } else if (type == "file_upload_end") {
        handle_upload_end(rt, ws, root);
    } else if (type == "file_download_start") {
        handle_download(rt, ws, root, from_io);
    } else if (type == "file_transfer_cancel") {
        std::lock_guard<std::mutex> lock(rt.mu);
        auto it = rt.uploads.find(root.str("taskId"));
        if (it != rt.uploads.end()) {
            if (it->second->file != INVALID_HANDLE_VALUE) CloseHandle(it->second->file);
            rt.uploads.erase(it);
        }
    } else if (type == "metrics_subscribe") {
        int64_t interval = root.i64("metricsIntervalMs", 0);
        if (interval <= 0) interval = 15000;
        if (interval < 1000) interval = 1000;
        if (interval > 60000) interval = 60000;
        {
            std::lock_guard<std::mutex> lock(rt.telemetry_mu);
            rt.telemetry_interval_ms = (int)interval;
            rt.telemetry_detail = root.boolean("metricsDetail", false);
            rt.telemetry_next_ms = unix_ms_now();
        }
    } else if (type == "host_inspect") {
        telemetry_inspect(rt, ws, root);
    } else if (type == "tcp_connect") {
        handle_tcp_connect(rt, ws, root);
    } else if (type == "tcp_listen") {
        handle_tcp_listen(rt, ws, root);
    } else if (type == "tcp_open") {
        handle_tcp_open(rt, ws, root);
    } else if (type == "tcp_close") {
        handle_tcp_close(rt, root);
    } else if (type == "client_update") {
        handle_client_update(rt, ws, root);
    }
}

static void tunnel_thread(Runtime& rt, std::atomic<bool>* stop, const std::string& device_id,
                          const std::string& fingerprint) {
    std::string query = "device=" + device_id + "&deviceIdentity=" + rt.identity +
                        "&reconnectProof=" + rt.proof;
    std::string url = ws_url(rt.server, "/native-desktop-tunnel", query);
    int backoff = rt.reconnect_min_ms;
    while (!stop->load() && !rt.stop.load()) {
        Tunnel tunnel;
        tunnel.rt = &rt;
        tunnel.device_id = device_id;
        std::string err;
        if (!fingerprint.empty()) {
            tunnel.quic = nx_quic_open(rt.server.c_str(), fingerprint.c_str(), device_id.c_str(),
                                       rt.identity.c_str(), rt.proof.c_str());
        }
        if (!tunnel.quic && !tunnel.ws.open(url, err)) {
            for (int i = 0; i < backoff && !stop->load(); i += 100) Sleep(100);
            backoff = std::min(backoff * 2, rt.reconnect_max_ms);
            continue;
        }
        backoff = rt.reconnect_min_ms;
        while (!stop->load() && !rt.stop.load()) {
            std::string msg;
            int rc;
            if (tunnel.quic) {
                void* data = nullptr;
                rc = nx_quic_read(tunnel.quic, &data);
                if (rc > 0) msg.assign(static_cast<const char*>(data), rc);
                std::free(data);
            } else {
                rc = tunnel.ws.recv(msg);
            }
            if (rc == 0) continue;
            if (rc < 0) break;
            if (msg.size() < 9) continue;
            uint8_t type = (uint8_t)msg[0];
            uint64_t id = 0;
            for (int i = 0; i < 8; ++i) id = (id << 8) | (uint8_t)msg[1 + i];
            if (type == 1) tunnel.start_stream(id);
            else if (type == 2) tunnel.enqueue(id, (const unsigned char*)msg.data() + 9, msg.size() - 9);
            else if (type == 3) tunnel.close_stream(id);
        }
        tunnel.shutdown();
        if (stop->load() || rt.stop.load()) break;
        Sleep(200);
    }
}

static std::string default_client_id() {
    char host[128] = {0};
    DWORD n = sizeof(host);
    if (!GetComputerNameA(host, &n)) host[0] = '\0';
    std::string out = "nx-";
    for (size_t i = 0; host[i] && out.size() < 64; ++i) {
        char c = host[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == '-') out.push_back(c);
    }
    if (out == "nx-") out += "windows";
    return out;
}

static int parse_duration_ms(const std::string& s) {
    int64_t total = 0;
    size_t pos = 0;
    while (pos < s.size()) {
        while (pos < s.size() && s[pos] == ' ') ++pos;
        if (pos >= s.size()) break;
        char* end = nullptr;
        long long v = std::strtoll(s.c_str() + pos, &end, 10);
        if (end == s.c_str() + pos || v < 0) return 0;
        pos = (size_t)(end - s.c_str());
        int64_t unit = 0;
        if (s.compare(pos, 2, "ms") == 0) { unit = 1; pos += 2; }
        else if (pos < s.size() && s[pos] == 's') { unit = 1000; pos += 1; }
        else if (pos < s.size() && s[pos] == 'm') { unit = 60000; pos += 1; }
        else if (pos < s.size() && s[pos] == 'h') { unit = 3600000; pos += 1; }
        else return 0;
        total += (int64_t)v * unit;
    }
    if (total <= 0) return 0;
    return (int)std::min<int64_t>(total, 2147483647);
}

static bool parse_bool(const std::string& s, bool fallback) {
    std::string v = ieq_lower(s);
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return fallback;
}

static std::string env_str(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

static void print_help() {
    std::printf(
        "Usage: rdev-client-nx [options]\n\n"
        "  --server, -s URL           RDev server URL(s)\n"
        "  --id, -i ID                Device ID\n"
        "  --display-name NAME        Dashboard display name\n"
        "  --password, -p PASSWORD    Device/SSH password\n"
        "  --shell, -S SHELL          Shell for ConPTY (default: %%COMSPEC%%)\n"
        "  --local-addr HOST:PORT     NX native desktop host endpoint\n"
        "  --local-key KEY            NX native desktop host authentication key (env NX_LOCAL_KEY)\n"
        "  --reconnect-min DURATION   Reconnect floor (default 1s)\n"
        "  --reconnect-max DURATION   Reconnect ceiling (default 30s)\n"
        "  --reconnect-delay DURATION Alias for --reconnect-min\n"
        "  --no-gui --gui             Accepted for compatibility\n"
        "  --no-auto-update --auto-update BOOL --update-interval DURATION\n"
        "  --version, -v              Print version\n"
        "  --help, -h                 Show help\n\n"
        "Environment: RDEV_SERVER, RDEV_ID, RDEV_DISPLAY_NAME, RDEV_PASSWORD,\n"
        "  RDEV_RECONNECT_MIN, RDEV_RECONNECT_MAX, NX_LOCAL_KEY\n");
}

static std::atomic<bool> g_stop{false};
static BOOL WINAPI on_console_ctrl(DWORD) { g_stop.store(true); return TRUE; }

static std::string register_json(const Runtime& rt) {
    const std::string desktop = "\"nativeDesktop\":{\"supported\":true,\"backend\":\"nx\",\"version\":\"" TAILREMOTE_VERSION "\",\"platform\":\"windows\",\"displayServer\":\"windows\"},";
    return "{\"type\":\"register\",\"clientId\":\"" + json_escape(rt.client_id) +
           "\",\"displayName\":\"" + json_escape(rt.display_name) +
           "\",\"instanceId\":\"" + rt.instance_id +
           "\",\"deviceIdentity\":\"" + rt.identity + "\",\"reconnectProof\":\"" + rt.proof +
           "\",\"clientVersion\":\"nx/" TAILREMOTE_VERSION "\",\"clientOS\":\"windows\","
           "\"password\":\"" + json_escape(rt.password) +
           "\"," + desktop +
           "\"fileOperations\":[\"create\",\"mkdir\",\"delete\",\"rename\",\"rename_directory\"],"
           "\"nativeIO\":true,\"nativeTelemetry\":true,\"canSelfUpdate\":true,\"canSwitchFlavor\":true}";
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }
    SetConsoleCtrlHandler(on_console_ctrl, TRUE);
    Runtime rt;
    bool min_set = false, max_set = false;
    std::string shell_arg;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&](std::string& dst) {
            if (i + 1 < argc) { dst = argv[++i]; return true; }
            return false;
        };
        if (a == "--help" || a == "-h") { print_help(); return 0; }
        else if (a == "--version" || a == "-v") {
            std::printf("rdev-client-nx " TAILREMOTE_VERSION " (windows)\n");
            return 0;
        }
        else if (a == "--server" || a == "-s") next(rt.server);
        else if (a == "--id" || a == "-i") next(rt.client_id);
        else if (a == "--display-name") next(rt.display_name);
        else if (a == "--password" || a == "-p") next(rt.password);
        else if (a == "--shell" || a == "-S") next(shell_arg);
        else if (a == "--local-addr") next(rt.local_addr);
        else if (a == "--local-key") next(rt.local_key);
        else if (a == "--reconnect-min" || a == "--reconnect-delay") {
            std::string v; if (next(v)) { int ms = parse_duration_ms(v); if (ms > 0) { rt.reconnect_min_ms = ms; min_set = true; } }
        } else if (a == "--reconnect-max") {
            std::string v; if (next(v)) { int ms = parse_duration_ms(v); if (ms > 0) { rt.reconnect_max_ms = ms; max_set = true; } }
        } else if (a == "--auto-update") { std::string v; next(v); }
        else if (a == "--update-interval") { std::string v; next(v); }
        else if (a == "--no-gui" || a == "--gui" || a == "--no-auto-update" ||
                 a == "--no-desktop" || a == "--no-airhand" || a == "--no-gpu-desktop-tunnel") {}
        else if (a == "--ssh-port" || a == "--instance-id" || a == "--gpu-desktop-local" || a == "--airhand-local" ||
                 a == "--airhand-quic-port" || a == "--gpu-desktop-mediafoundation" ||
                 a == "--gpu-desktop-nvenc" || a == "--gpu-desktop-windows-capture-source") {
            std::string v; next(v);
        }
        else if (a.rfind("--server=", 0) == 0) rt.server = a.substr(9);
        else if (a.rfind("--id=", 0) == 0) rt.client_id = a.substr(5);
        else if (a.rfind("--display-name=", 0) == 0) rt.display_name = a.substr(15);
        else if (a.rfind("--password=", 0) == 0) rt.password = a.substr(11);
        else if (a.rfind("--shell=", 0) == 0) shell_arg = a.substr(8);
        else if (a.rfind("--ssh-port=", 0) == 0 || a.rfind("--gpu-desktop-", 0) == 0 || a.rfind("--airhand-", 0) == 0) {}
        else { std::fprintf(stderr, "Unknown option: %s\n", a.c_str()); return 1; }
    }
    if (rt.server.empty()) rt.server = env_str("RDEV_SERVER");
    if (rt.client_id.empty()) rt.client_id = env_str("RDEV_ID");
    if (rt.display_name.empty()) rt.display_name = env_str("RDEV_DISPLAY_NAME");
    if (rt.password.empty()) rt.password = env_str("RDEV_PASSWORD");
    if (!shell_arg.empty()) rt.shell = shell_arg;
    else rt.shell = env_str("RDEV_SHELL");

    if (rt.local_key.empty()) rt.local_key = env_str("NX_LOCAL_KEY").empty() ? env_str("TAILREMOTE_LOCAL_KEY") : env_str("NX_LOCAL_KEY");
    if (rt.local_addr.empty()) rt.local_addr = "127.0.0.1:17581";
    if (rt.local_key.empty()) { std::fprintf(stderr, "Error: an NX native desktop host and local key are required\n"); return 1; }
    if (!min_set) { int ms = parse_duration_ms(env_str("RDEV_RECONNECT_MIN")); if (ms <= 0) ms = parse_duration_ms(env_str("RDEV_RECONNECT_DELAY")); if (ms > 0) rt.reconnect_min_ms = ms; }
    if (!max_set) { int ms = parse_duration_ms(env_str("RDEV_RECONNECT_MAX")); if (ms > 0) rt.reconnect_max_ms = ms; }
    if (rt.reconnect_max_ms < rt.reconnect_min_ms) rt.reconnect_max_ms = rt.reconnect_min_ms;
    if (rt.server.empty()) {
        std::fprintf(stderr, "Error: --server is required\n");
        print_help();
        return 1;
    }
    char identity[65], proof[65];
    char* id = nx_identity(rt.server.c_str(), rt.client_id.c_str(), default_client_id().c_str(), identity, proof);
    if (!id) {
        std::fprintf(stderr, "failed to load RDev identity\n");
        return 1;
    }
    rt.client_id = id;
    free(id);
    rt.identity = identity;
    rt.proof = proof;
    if (rt.display_name.empty()) {
        char host[128] = {0}; DWORD n = sizeof(host);
        GetComputerNameA(host, &n);
        rt.display_name = host[0] ? host : rt.client_id;
    }
    rt.instance_id = random_hex(16);
    rt.telemetry_collector = nx_telemetry_start();
    std::printf("rdev-client-nx " TAILREMOTE_VERSION " (windows)\n");
    std::printf("  Server: %s\n  ID: %s\n  Desktop: %s\n", rt.server.c_str(), rt.client_id.c_str(),
                rt.local_addr.empty() ? "RDev" : rt.local_addr.c_str());
    std::fflush(stdout);

    int backoff = rt.reconnect_min_ms;
    while (!g_stop.load()) {
        rt.stop.store(false);
        Ws ws;
        std::string url = ws_url(rt.server, "/ws");
        std::string err;
        if (!ws.open(url, err)) {
            log_line("control connect failed: " + err);
            for (int i = 0; i < backoff && !g_stop.load(); i += 100) Sleep(100);
            backoff = std::min(backoff * 2, rt.reconnect_max_ms);
            continue;
        }
        std::string reg = register_json(rt);
        if (!ws.send(reg.data(), reg.size(), false)) { ws.close(); Sleep(1000); continue; }
        bool registered = false;
        std::string assigned = rt.client_id;
        std::string fingerprint;
        bool native_io = false, native_telemetry = false;
        for (int tries = 0; tries < 50 && !g_stop.load(); ++tries) {
            std::string msg;
            int rc = ws.recv(msg);
            if (rc == 0) continue;
            if (rc < 0) break;
            auto doc = tv::JsonDoc::parse(msg);
            if (doc && doc.root().str("type") == "register") {
                std::string cid = doc.root().str("clientId");
                if (!cid.empty()) assigned = cid;
                fingerprint = doc.root().str("nativeQuicFingerprint");
                native_io = doc.root().boolean("nativeIO");
                native_telemetry = doc.root().boolean("nativeTelemetry");
                registered = true;
                break;
            }
        }
        if (!registered) { ws.close(); Sleep(1000); continue; }
        backoff = rt.reconnect_min_ms;
        rt.telemetry_interval_ms = 15000;
        rt.telemetry_detail = false;
        rt.telemetry_next_ms = unix_ms_now() + 1200;
        send_host_profile(rt, &ws);
        std::atomic<bool> telemetry_stop{false};
        std::thread telemetry_thread([&rt, &ws, &telemetry_stop]() {
            while (!telemetry_stop.load() && !g_stop.load()) {
                int interval = 0;
                bool detail = false;
                {
                    std::lock_guard<std::mutex> lock(rt.telemetry_mu);
                    const auto now = unix_ms_now();
                    if (now >= rt.telemetry_next_ms) {
                        interval = rt.telemetry_interval_ms;
                        detail = rt.telemetry_detail;
                        rt.telemetry_next_ms = now + interval;
                    }
                }
                if (interval > 0) {
                    char* message = nx_telemetry_collect(rt.telemetry_collector, interval, detail);
                    if (message) send_text(&ws, message);
                    nx_telemetry_free(message);
                }
                Sleep(200);
            }
        });
        std::atomic<bool> tunnel_stop{false};
        std::thread desktop_tunnel(tunnel_thread, std::ref(rt), &tunnel_stop, assigned, fingerprint);
        struct IOContext { Runtime& rt; Ws& ws; } context{rt, ws};
        if (native_io) {
            ws.io = nx_io_start(rt.server.c_str(), fingerprint.c_str(), assigned.c_str(),
                                rt.identity.c_str(), rt.proof.c_str(), native_telemetry, &context,
                                [](void* ctx, const void* data, size_t len, int binary) {
                auto& io = *static_cast<IOContext*>(ctx);
                std::string msg(static_cast<const char*>(data), len);
                if (binary) handle_binary(io.rt, &io.ws, msg);
                else handle_control_text(io.rt, &io.ws, msg, true);
            });
        }
        while (!g_stop.load()) {
            std::string msg;
            int rc = ws.recv(msg);
            if (rc == 0) continue;
            if (rc < 0) break;
            if (!msg.empty() && msg[0] == '{') handle_control_text(rt, &ws, msg);
            else handle_binary(rt, &ws, msg);
        }
        telemetry_stop.store(true);
        telemetry_thread.join();
        tunnel_stop.store(true);
        desktop_tunnel.join();
        nx_io_stop(ws.io.load());
        runtime_cleanup(rt);
        ws.close();
        if (g_stop.load()) break;
        log_line("disconnected, reconnecting");
        for (int i = 0; i < backoff && !g_stop.load(); i += 100) Sleep(100);
        backoff = std::min(backoff * 2, rt.reconnect_max_ms);
    }
    nx_telemetry_stop(rt.telemetry_collector);
    WSACleanup();
    return 0;
}
