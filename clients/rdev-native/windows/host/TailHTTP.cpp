#include "TailHTTP.h"
#include "WinFs.h"
#include <ws2tcpip.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <thread>

namespace tv::http {
namespace {
using View = std::string_view;
constexpr size_t headerLimit = 65536;
std::string lower(View text) {
    std::string result(text);
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}
View trim(View s) {
    auto first = s.find_first_not_of(" \t");
    return first == s.npos ? View{} : s.substr(first, s.find_last_not_of(" \t") - first + 1);
}
View take(View& s, char delim) {
    auto i = s.find(delim);
    auto part = s.substr(0, i);
    s = i == s.npos ? View{} : s.substr(i + 1);
    return part;
}
bool token(View s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               View("!#$%&'*+-.^_`|~").find(char(c)) != View::npos;
    });
}
bool field(View line, View& key, View& value) {
    if (line.find(':') == line.npos) return false;
    key = take(line, ':');
    value = trim(line);
    return token(key) && std::none_of(value.begin(), value.end(), [](unsigned char c){
        return (c < 32 && c != '\t') || c == 127;
    });
}
bool number(View text, uint64_t& n, int base) {
    if (text.empty()) return false;
    auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n, base);
    return ec == std::errc{} && end == text.data() + text.size();
}
bool decode(View input, std::string& out, bool query) {
    for (size_t i = 0; i < input.size(); ++i) {
        unsigned char c = input[i];
        if (c == '%') {
            uint64_t byte;
            if (input.size()-i < 3 || !number(input.substr(i+1, 2), byte, 16)) return false;
            c = static_cast<unsigned char>(byte);
            i += 2;
        } else if (query && c == '+') c = ' ';
        if (c < 32 || c == 127) return false;
        out += char(c);
    }
    return true;
}
bool writeAll(SOCKET socket, View data) {
    while (!data.empty()) {
        int n = send(socket, data.data(), int(std::min<size_t>(65536, data.size())), 0);
        if (n <= 0) return false;
        data.remove_prefix(n);
    }
    return true;
}

// A connection owns its buffer across every header, body and subsequent request.
struct Input {
    SOCKET socket;
    std::array<char, 16384> buffer;
    View pending;
    ULONGLONG headerDeadline = 0;
    bool setRecvTimeout(DWORD ms) {
        return setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&ms), sizeof(ms)) == 0;
    }
    bool refill() {
        if (!pending.empty()) return true;
        if (headerDeadline) {
            ULONGLONG now = GetTickCount64();
            if (now >= headerDeadline) return false;
            DWORD rem = DWORD(std::min<ULONGLONG>(30000, headerDeadline - now));
            if (rem == 0) rem = 1;
            setRecvTimeout(rem);
        }
        int n = recv(socket, buffer.data(), int(buffer.size()), 0);
        if (n <= 0) return false;
        pending = View(buffer.data(), n);
        return true;
    }
    int line(std::string& out, size_t& budget) {
        out.clear();
        while (refill()) {
            auto lf = pending.find('\n');
            auto n = lf == pending.npos ? pending.size() : lf + 1;
            if (n > budget) return 431;
            budget -= n;
            out.append(pending.substr(0, n));
            pending.remove_prefix(n);
            if (lf != View::npos) {
                if (!out.ends_with("\r\n")) return 400;
                out.resize(out.size()-2);
                return 200;
            }
        }
        return 0;
    }
    bool bytes(uint64_t count, const Sink& consume) {
        while (count) {
            if (!refill()) return false;
            size_t n = size_t(std::min<uint64_t>(count, pending.size()));
            if (!consume(pending.data(), n)) return false;
            pending.remove_prefix(n);
            count -= n;
        }
        return true;
    }
    bool chunks(const Sink& consume) {
        std::string s;
        for (;;) {
            size_t budget = headerLimit;
            if (line(s, budget) != 200) return false;
            uint64_t n;
            auto semi = View(s).find(';');
            View sizePart = View(s).substr(0, semi);
            while (!sizePart.empty() && (sizePart.back() == ' ' || sizePart.back() == '\t')) sizePart.remove_suffix(1);
            if (!number(sizePart, n, 16)) return false;
            if (semi != View::npos) {
                View ext = View(s).substr(semi + 1);
                bool inQuotes = false, escaped = false;
                for (unsigned char c : ext) {
                    if (c == 0 || c == '\r' || c == '\n' || (c < 0x20 && c != '\t') || c == 0x7f) return false;
                    if (inQuotes) {
                        if (escaped) escaped = false;
                        else if (c == '\\') escaped = true;
                        else if (c == '"') inQuotes = false;
                    } else if (c == '"') {
                        inQuotes = true;
                    }
                }
                if (inQuotes) return false;
            }
            if (!n) {
                View k, v;
                while (line(s, budget) == 200) {
                    if (s.empty()) return true;
                    if (!field(s, k, v)) return false;
                }
                return false;
            }
            if (!bytes(n, consume)) return false;
            budget = 2;
            if (line(s, budget) != 200 || !s.empty()) return false;
        }
    }
};

int headers(Input& in, Request& req) {
    size_t budget = headerLimit;
    std::string s;
    in.headerDeadline = 0;
    in.setRecvTimeout(30000);
    if (!in.refill()) return 0;
    in.headerDeadline = GetTickCount64() + 30000;
    struct DeadlineReset {
        Input& in;
        ~DeadlineReset() { in.headerDeadline = 0; in.setRecvTimeout(30000); }
    } reset{in};
    int status = in.line(s, budget);
    if (status != 200) return status;
    View start(s);
    req.method = take(start, ' ');
    auto target = take(start, ' ');
    if (start != "HTTP/1.1" || !token(req.method) || !target.starts_with('/') ||
        !decode(take(target, '?'), req.path, false)) return 400;
    while (!target.empty()) {
        auto pair = take(target, '&');
        std::string key, value;
        if (!decode(take(pair, '='), key, true) || !decode(pair, value, true)) return 400;
        req.params.try_emplace(std::move(key), std::move(value));
    }
    bool haveLength = false;
    while ((status = in.line(s, budget)) == 200 && !s.empty()) {
        View k, v;
        if (!field(s, k, v)) return 400;
        auto key = lower(k);
        if (key == "content-length") {
            for (;;) {
                auto comma = v.find(',');
                uint64_t n;
                if (!number(trim(take(v, ',')), n, 10) || (haveLength && n != req.contentLength)) return 400;
                haveLength = true;
                req.contentLength = n;
                if (comma == v.npos) break;
            }
            req.headers[key] = std::to_string(req.contentLength);
        } else {
            auto [it, inserted] = req.headers.try_emplace(key, v);
            if (!inserted) {
                if (key == "host" || key == "transfer-encoding") return 400;
                it->second += ", ";
                it->second += v;
            }
        }
    }
    if (status != 200) return status;
    if (req.has_header("host")) {
        std::string h = req.get_header_value("host");
        if (h.empty()) return 400;
        for (unsigned char c : h) {
            if (c <= 0x20 || c == 0x7f || c == '/' || c == '\\' || c == '@' || c == '?' || c == '#') return 400;
        }
    }
    if (req.has_header("transfer-encoding") &&
        (haveLength || lower(req.get_header_value("transfer-encoding")) != "chunked")) return 400;
    return 200;
}

bool match(View pattern, Request& r) {
    auto pos = pattern.find('{');
    if (pos == pattern.npos) return pattern == r.path;
    View path(r.path);
    auto suffix = pattern.substr(pattern.find('}', pos) + 1);
    if (!path.starts_with(pattern.substr(0, pos))) return false;
    path.remove_prefix(pos);
    if (!path.ends_with(suffix)) return false;
    path.remove_suffix(suffix.size());
    if (path.empty() || path.find('/') != path.npos) return false;
    if (pattern.substr(pos).starts_with("{session}") && path.find_first_not_of("0123456789abcdefABCDEF-") != path.npos) return false;
    r.segment = path;
    return true;
}
bool closeRequested(const Request& req) {
    auto value = lower(req.get_header_value("connection"));
    View list(value);
    while (!list.empty()) if (trim(take(list, ',')) == "close") return true;
    return false;
}
bool respond(SOCKET s, Response& res, bool head, bool close) {
    bool hasCacheControl = false;
    for (const auto& [k, _] : res.headers) {
        if (lower(k) == "cache-control") { hasCacheControl = true; break; }
    }
    if (!hasCacheControl) res.set_header("Cache-Control", "no-store");
    res.set_header("X-Content-Type-Options", "nosniff");
    res.set_header("X-Frame-Options", "DENY");
    res.set_header("Content-Length", std::to_string(res.provider ? res.fileSize : res.body.size()));
    if (close) res.set_header("Connection", "close");
    std::string out = "HTTP/1.1 " + std::to_string(res.status) + " \r\n";
    for (const auto& [k, v] : res.headers) out += k + ": " + v + "\r\n";
    out += "\r\n";
    if (!head && !res.provider && !res.body.empty() && res.body.size() <= 16384) {
        out.append(res.body);
        return writeAll(s, out);
    }
    if (!writeAll(s, out)) return false;
    if (head) return true;
    if (res.provider) return res.provider([s](const char* p, size_t n){ return writeAll(s, {p, n}); });
    return writeAll(s, res.body);
}
void lingerClose(SOCKET s) {
    shutdown(s, SD_SEND);
    DWORD ms = 100;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    char buf[8192];
    auto deadline = GetTickCount64() + ms;
    while (GetTickCount64() < deadline && recv(s, buf, sizeof(buf), 0) > 0) {}
}
} // namespace

TransferPacer& globalTransferPacer() {
    static TransferPacer pacer;
    return pacer;
}

uint64_t TransferPacer::monotonicNowNs() {
    static const uint64_t freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? static_cast<uint64_t>(f.QuadPart) : 1ull;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const uint64_t ticks = static_cast<uint64_t>(now.QuadPart);
    const uint64_t sec = ticks / freq;
    const uint64_t rem = ticks % freq;
    return sec * 1'000'000'000ull + (rem * 1'000'000'000ull) / freq;
}

void TransferPacer::sessionStarted() {
    std::lock_guard lock(mutex_);
    ++activeSessions_;
}

void TransferPacer::sessionEnded() {
    std::lock_guard lock(mutex_);
    if (activeSessions_ > 0) --activeSessions_;
    if (activeSessions_ == 0) {
        capBytesPerSec_.store(0, std::memory_order_release);
        clock_ = {};
    }
}

void TransferPacer::noteCongestion() {
    const uint64_t now = monotonicNowNs();
    std::lock_guard lock(mutex_);
    if (activeSessions_ <= 0) return;
    const uint64_t cap = capBytesPerSec_.load(std::memory_order_relaxed);
    const uint64_t next = tr_pacer_congest(&clock_, cap, now);
    if (next != cap) capBytesPerSec_.store(next, std::memory_order_release);
}

uint64_t TransferPacer::reserveDeadlineNs(size_t bytes) {
    if (bytes == 0 || capBytesPerSec_.load(std::memory_order_acquire) == 0) {
        return 0;
    }
    const uint64_t now = monotonicNowNs();
    std::lock_guard lock(mutex_);
    const uint64_t cap = capBytesPerSec_.load(std::memory_order_relaxed);
    uint64_t next = cap;
    const uint64_t deadline = tr_pacer_reserve(&clock_, &next, now, bytes);
    if (next != cap) capBytesPerSec_.store(next, std::memory_order_release);
    return deadline;
}

void TransferPacer::pace(size_t bytes, const std::atomic<bool>* abort) {
    const uint64_t target = reserveDeadlineNs(bytes);
    if (target == 0) {
        return;
    }
    const uint64_t sliceNs = abort ? TR_PACER_ABORT_SLICE_NS : TR_PACER_MAX_WAIT_NS;
    for (;;) {
        if (abort && abort->load(std::memory_order_relaxed)) {
            return;
        }
        const uint64_t now = monotonicNowNs();
        if (now >= target || capBytesPerSec_.load(std::memory_order_acquire) == 0) {
            return;
        }
        const uint64_t waitNs = std::min(sliceNs, target - now);
        if (waitNs < TR_PACER_MIN_WAIT_NS) {
            return;
        }
        Sleep(static_cast<DWORD>(waitNs / 1'000'000ull));
    }
}

bool Request::has_header(View k) const { return headers.contains(lower(k)); }
std::string Request::get_header_value(View k) const {
    auto it = headers.find(lower(k));
    return it == headers.end() ? "" : it->second;
}
std::string Request::get_param_value(const std::string& k) const {
    auto it = params.find(k);
    return it == params.end() ? "" : it->second;
}
void Response::set_content(std::string data, std::string type) {
    provider = {};
    body = std::move(data);
    set_header("Content-Type", std::move(type));
}
bool Response::file(HANDLE raw, std::string type) {
    if (!raw || raw == INVALID_HANDLE_VALUE) return false;
    std::shared_ptr<void> handle(raw, [](void* h) { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); });
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(raw, &sz) || sz.QuadPart < 0) return false;
    fileSize = static_cast<uint64_t>(sz.QuadPart);
    set_header("Content-Type", std::move(type));
    const std::atomic<bool>* abort = stopFlag;
    provider = [handle, size=fileSize, abort](const Sink& sink) {
        char buf[65536];
        const bool paceTransfer = size >= (256ull * 1024);
        for (auto left = size; left;) {
            if (abort && abort->load(std::memory_order_relaxed)) return false;
            DWORD want = static_cast<DWORD>(std::min<uint64_t>(sizeof(buf), left));
            DWORD got = 0;
            if (!ReadFile(handle.get(), buf, want, &got, nullptr) || got == 0) return false;
            if (paceTransfer) {
                globalTransferPacer().pace(got, abort);
                if (abort && abort->load(std::memory_order_relaxed)) return false;
            }
            if (!sink(buf, got)) return false;
            left -= got;
        }
        return true;
    };
    return true;
}
bool Response::file(const std::wstring& path, std::string type) {
    HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    return file(raw, std::move(type));
}
void Server::mount(const std::wstring& path) {
    root = fs::canonicalPath(path);
}
bool Server::staticFile(const std::string& path, Response& res) const {
    if (root.empty()) return false;
    View rest(path);
    rest.remove_prefix(1);
    if (rest.empty()) rest = "index.html";
    std::wstring file = root;
    while (!rest.empty()) {
        auto part = take(rest, '/');
        if (part.empty() || part == "." || part == ".." || part.ends_with('.') || part.ends_with(' ') ||
            part.find_first_of("\\:*?\"<>|") != part.npos) return false;
        int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), int(part.size()), nullptr, 0);
        if (wlen <= 0) return false;
        std::wstring wpart(wlen, L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), int(part.size()), wpart.data(), wlen) <= 0)
            return false;
        file = fs::join(file, wpart);
    }
    file = fs::canonicalPath(file);
    if (file.empty() || !fs::isRegularFile(file)) return false;
    if (!fs::isPathWithinRoot(file, root)) return false;
    std::wstring wext = fs::extension(file);
    std::string ext;
    ext.reserve(wext.size());
    for (wchar_t c : wext) {
        if (c < 0x80) ext.push_back(static_cast<char>(c));
        else { ext.clear(); break; }
    }
    static const Fields types{{".html","text/html"},{".js","text/javascript"},{".css","text/css"},
                              {".webp","image/webp"},{".png","image/png"},{".svg","image/svg+xml"}};
    auto it = types.find(lower(ext));
    return res.file(file, it == types.end() ? "application/octet-stream" : it->second);
}

void Server::serve(SOCKET s, std::string peer, int port) {
    Input input{s, {}, {}};
    for (;;) {
        Request req;
        req.remote_addr = peer;
        req.remote_port = port;
        Response res;
        res.stopFlag = &stopping_;
        int status = headers(input, req);
        if (!status) break;
        bool chunked = req.has_header("transfer-encoding");
        bool consumed = !chunked && !req.contentLength;
        auto expect = lower(req.get_header_value("expect"));
        bool close = status != 200 || closeRequested(req);
        ContentReader read = [&](const Sink& sink) {
            if (consumed) return true;
            if (!expect.empty() && !writeAll(s, "HTTP/1.1 100 Continue\r\n\r\n")) return false;
            consumed = chunked ? input.chunks(sink) : input.bytes(req.contentLength, sink);
            return consumed;
        };
        if (status != 200) res.status = status;
        else if (!expect.empty() && expect != "100-continue") { res.status = 417; close = true; }
        else if (!pre || pre(req, res) == HandlerResponse::Unhandled) {
            auto method = req.method == "HEAD" ? "GET" : req.method;
            auto route = std::find_if(routes.begin(), routes.end(), [&](const Route& r){
                return r.method == method && match(r.path, req);
            });
            if (route == routes.end()) {
                if (method != "GET" || !staticFile(req.path, res)) res.status = 404;
            } else if (route->stream) route->stream(req, res, read);
            else {
                bool ok = (method == "GET");
                if (!ok) {
                    input.headerDeadline = GetTickCount64() + 30000;
                    struct BodyDeadlineReset {
                        Input& in;
                        ~BodyDeadlineReset() { in.headerDeadline = 0; in.setRecvTimeout(30000); }
                    } bodyReset{input};
                    ok = read([&](const char* p, size_t n){ req.body.append(p, n); return true; });
                }
                if (ok) route->handler(req, res);
                else res.status = 400;
            }
        }
        close |= !consumed;
        if (!respond(s, res, req.method == "HEAD", close)) break;
        if (close) { lingerClose(s); break; }
    }
}
Server::Server() {
    WSADATA data;
    wsaOk_ = (WSAStartup(MAKEWORD(2, 2), &data) == 0);
}
Server::~Server() { stop(); if (wsaOk_) WSACleanup(); }
int Server::bind(const char* address, int port) {
    if (!wsaOk_) return -1;
    addrinfo hints{}, *ai = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    if (getaddrinfo(address, std::to_string(port).c_str(), &hints, &ai)) return -1;
    std::lock_guard lock(mutex);
    SOCKET s = socket(ai->ai_family, SOCK_STREAM, IPPROTO_TCP);
    BOOL exclusive = TRUE;
    sockaddr_storage bound{};
    int len = sizeof(bound);
    int result = -1;
    if (s != INVALID_SOCKET && listener == INVALID_SOCKET &&
        !setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char*>(&exclusive), sizeof(exclusive)) &&
        !::bind(s, ai->ai_addr, int(ai->ai_addrlen)) && !listen(s, SOMAXCONN) &&
        !getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len)) {
        listener = s;
        stopping_.store(false, std::memory_order_release);
        result = ntohs(bound.ss_family == AF_INET ? reinterpret_cast<sockaddr_in*>(&bound)->sin_port
                                                  : reinterpret_cast<sockaddr_in6*>(&bound)->sin6_port);
    } else if (s != INVALID_SOCKET) closesocket(s);
    freeaddrinfo(ai);
    return result;
}
void Server::listen_after_bind() {
    std::unique_lock lock(mutex);
    while (listener != INVALID_SOCKET) {
        SOCKET listening = listener;
        lock.unlock();
        sockaddr_storage addr{};
        int len = sizeof(addr);
        SOCKET s = accept(listening, reinterpret_cast<sockaddr*>(&addr), &len);
        int acceptErr = (s == INVALID_SOCKET) ? WSAGetLastError() : 0;
        lock.lock();
        if (s == INVALID_SOCKET) {
            if (listener == INVALID_SOCKET) break;
            if (acceptErr == WSAECONNRESET || acceptErr == WSAEINTR ||
                acceptErr == WSAEWOULDBLOCK || acceptErr == WSAEMFILE || acceptErr == WSAENOBUFS) {
                if (acceptErr == WSAEMFILE || acceptErr == WSAENOBUFS) Sleep(10);
                continue;
            }
            break;
        }
        if (listener == INVALID_SOCKET || workers.size() >= 64) { closesocket(s); continue; }
        BOOL nodelay = TRUE;
        (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        DWORD ms = 30000;
        if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&ms), sizeof(ms)) ||
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char*>(&ms), sizeof(ms))) {
            closesocket(s);
            continue;
        }
        insertUnique(workers, s);
        std::thread([this, s, addr, len]{
            char host[NI_MAXHOST], port[NI_MAXSERV];
            if (!getnameinfo(reinterpret_cast<const sockaddr*>(&addr), len, host, sizeof(host),
                             port, sizeof(port), NI_NUMERICHOST | NI_NUMERICSERV))
                serve(s, host, std::atoi(port));
            std::lock_guard finished(mutex);
            closesocket(s);
            std::erase(workers, s);
            done.notify_all();
        }).detach();
    }
    done.wait(lock, [&]{ return workers.empty(); });
}
void Server::stop() {
    std::lock_guard lock(mutex);
    stopping_.store(true, std::memory_order_release);
    if (listener != INVALID_SOCKET) { closesocket(listener); listener = INVALID_SOCKET; }
    for (auto s : workers) {
        shutdown(s, SD_BOTH);
        // Winsock can leave a synchronous recv pending after SD_RECEIVE.
        CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
    }
}
} // namespace tv::http
