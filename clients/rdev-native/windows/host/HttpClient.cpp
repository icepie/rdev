#include "HttpClient.h"
#include "WinFs.h"
#include <windows.h>
#include <winhttp.h>
#include <memory>

namespace tv::http {
namespace {

using HttpHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

struct CrackedUrl {
    std::wstring host;
    std::wstring pathAndQuery;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    bool secure = true;
    bool ok = false;
};

CrackedUrl crackUrl(const std::wstring& url) {
    CrackedUrl out;
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[512]{};
    wchar_t pathBuf[2048]{};
    wchar_t extraBuf[1024]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = ARRAYSIZE(hostBuf);
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = ARRAYSIZE(pathBuf);
    uc.lpszExtraInfo = extraBuf;
    uc.dwExtraInfoLength = ARRAYSIZE(extraBuf);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return out;
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) return out;
    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out.pathAndQuery.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) out.pathAndQuery.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (out.pathAndQuery.empty()) out.pathAndQuery = L"/";
    out.port = uc.nPort;
    out.secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.ok = !out.host.empty();
    return out;
}

HttpHandle openSession(const wchar_t* userAgent) {
    HINTERNET h = WinHttpOpen(userAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h) {
        h = WinHttpOpen(userAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    return HttpHandle(h, WinHttpCloseHandle);
}

bool openGetRequest(const std::wstring& url,
                    const wchar_t* userAgent,
                    const wchar_t* extraHeaders,
                    int connectTimeoutMs,
                    int recvTimeoutMs,
                    HttpHandle& sessionOut,
                    HttpHandle& connOut,
                    HttpHandle& reqOut,
                    std::string& error) {
    auto u = crackUrl(url);
    if (!u.ok) {
        error = "Invalid URL";
        return false;
    }
    sessionOut = openSession(userAgent);
    if (!sessionOut) {
        error = "WinHTTP init failed";
        return false;
    }
    WinHttpSetTimeouts(sessionOut.get(), connectTimeoutMs, connectTimeoutMs, connectTimeoutMs, recvTimeoutMs);
    connOut = HttpHandle(WinHttpConnect(sessionOut.get(), u.host.c_str(), u.port, 0), WinHttpCloseHandle);
    if (!connOut) {
        error = "Connection failed";
        return false;
    }
    DWORD flags = u.secure ? WINHTTP_FLAG_SECURE : 0;
    reqOut = HttpHandle(WinHttpOpenRequest(connOut.get(), L"GET", u.pathAndQuery.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags),
                        WinHttpCloseHandle);
    if (!reqOut) {
        error = "Request init failed";
        return false;
    }
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!WinHttpSetOption(reqOut.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects))) {
        error = "Request config failed";
        return false;
    }

    if (!WinHttpSendRequest(reqOut.get(),
                            extraHeaders ? extraHeaders : WINHTTP_NO_ADDITIONAL_HEADERS,
                            extraHeaders ? DWORD(-1) : 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(reqOut.get(), nullptr)) {
        error = "Network request failed (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    DWORD status = 0, sz = sizeof(status);
    if (!WinHttpQueryHeaders(reqOut.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) {
        error = "HTTP " + std::to_string(status);
        return false;
    }
    return true;
}

} // namespace

Connection::Connection(Connection&& other) noexcept
    : ownedSession_(other.ownedSession_), conn_(other.conn_), lastError_(other.lastError_) {
    other.ownedSession_ = nullptr;
    other.conn_ = nullptr;
    other.lastError_ = 0;
}

Connection& Connection::operator=(Connection&& other) noexcept {
    if (this != &other) {
        if (conn_) WinHttpCloseHandle(conn_);
        if (ownedSession_) WinHttpCloseHandle(ownedSession_);
        ownedSession_ = other.ownedSession_;
        conn_ = other.conn_;
        lastError_ = other.lastError_;
        other.ownedSession_ = nullptr;
        other.conn_ = nullptr;
        other.lastError_ = 0;
    }
    return *this;
}

Connection::~Connection() {
    if (conn_) WinHttpCloseHandle(conn_);
    if (ownedSession_) WinHttpCloseHandle(ownedSession_);
}

ClientResponse Connection::send(const RequestOptions& opts) const {
    ClientResponse res;
    if (!conn_) {
        res.winHttpError = lastError_;
        return res;
    }
    DWORD flags = opts.secure ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle req(WinHttpOpenRequest(conn_, opts.method, opts.path, nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags),
                   WinHttpCloseHandle);
    if (!req) {
        res.winHttpError = GetLastError();
        return res;
    }
    DWORD redirects = opts.followRedirects ? WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP
                                           : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(req.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects))) {
        res.winHttpError = GetLastError();
        return res;
    }
    const DWORD bodyLen = static_cast<DWORD>(opts.body.size());
    void* bodyPtr = bodyLen > 0 ? const_cast<char*>(opts.body.data()) : WINHTTP_NO_REQUEST_DATA;
    const wchar_t* hdrs = (opts.headers && opts.headers[0]) ? opts.headers : WINHTTP_NO_ADDITIONAL_HEADERS;
    const DWORD hdrLen = (opts.headers && opts.headers[0]) ? DWORD(-1) : 0;
    if (!WinHttpSendRequest(req.get(), hdrs, hdrLen, bodyPtr, bodyLen, bodyLen, 0) ||
        !WinHttpReceiveResponse(req.get(), nullptr)) {
        res.winHttpError = GetLastError();
        return res;
    }
    DWORD status = 0, sz = sizeof(status);
    if (!WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
        res.winHttpError = GetLastError();
        return res;
    }
    res.status = status;
    if (opts.responseHeaderName && opts.responseHeaderName[0]) {
        wchar_t hdrBuf[256]{};
        DWORD hdrBytes = sizeof(hdrBuf);
        if (WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_CUSTOM, opts.responseHeaderName,
                                hdrBuf, &hdrBytes, WINHTTP_NO_HEADER_INDEX)) {
            res.responseHeader = hdrBuf;
        }
    }
    char buf[8192];
    DWORD count = 0;
    for (;;) {
        if (opts.shouldCancel && opts.shouldCancel()) {
            return res;
        }
        if (!WinHttpReadData(req.get(), buf, sizeof(buf), &count)) {
            res.winHttpError = GetLastError();
            return res;
        }
        if (count == 0) break;
        if (res.body.size() + count > opts.maxBytes) {
            res.truncated = true;
            res.transportOk = true;
            return res;
        }
        res.body.append(buf, count);
    }
    res.transportOk = true;
    return res;
}

Session::Session(bool noProxy,
                 int resolveTimeoutMs,
                 int connectTimeoutMs,
                 int sendTimeoutMs,
                 int recvTimeoutMs,
                 const wchar_t* userAgent) {
    if (noProxy) {
        session_ = WinHttpOpen(userAgent, WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    } else {
        auto h = openSession(userAgent);
        session_ = h.release();
    }
    if (session_) {
        WinHttpSetTimeouts(session_, resolveTimeoutMs, connectTimeoutMs, sendTimeoutMs, recvTimeoutMs);
    }
}

Session::Session(Session&& other) noexcept : session_(other.session_) {
    other.session_ = nullptr;
}

Session& Session::operator=(Session&& other) noexcept {
    if (this != &other) {
        if (session_) WinHttpCloseHandle(session_);
        session_ = other.session_;
        other.session_ = nullptr;
    }
    return *this;
}

Session::~Session() {
    if (session_) WinHttpCloseHandle(session_);
}

Connection Session::connect(const wchar_t* host, uint16_t port) const {
    Connection c;
    if (!session_) return c;
    c.conn_ = WinHttpConnect(session_, host, port, 0);
    if (!c.conn_) c.lastError_ = GetLastError();
    return c;
}

Connection connectDirect(const wchar_t* host,
                         uint16_t port,
                         int resolveTimeoutMs,
                         int connectTimeoutMs,
                         int sendTimeoutMs,
                         int recvTimeoutMs,
                         const wchar_t* userAgent) {
    Connection c;
    HINTERNET s = WinHttpOpen(userAgent, WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    if (!s) {
        c.lastError_ = GetLastError();
        return c;
    }
    WinHttpSetTimeouts(s, resolveTimeoutMs, connectTimeoutMs, sendTimeoutMs, recvTimeoutMs);
    HINTERNET conn = WinHttpConnect(s, host, port, 0);
    if (!conn) {
        c.lastError_ = GetLastError();
        WinHttpCloseHandle(s);
        return c;
    }
    c.ownedSession_ = s;
    c.conn_ = conn;
    return c;
}

ClientResponse requestDirect(const wchar_t* host,
                       uint16_t port,
                       const RequestOptions& opts,
                       int resolveTimeoutMs,
                       int connectTimeoutMs,
                       int sendTimeoutMs,
                       int recvTimeoutMs,
                       const wchar_t* userAgent) {
    auto conn = connectDirect(host, port, resolveTimeoutMs, connectTimeoutMs,
                              sendTimeoutMs, recvTimeoutMs, userAgent);
    return conn.send(opts);
}

bool getString(const std::wstring& url,
               std::string& body,
               std::string& error,
               const wchar_t* userAgent,
               const wchar_t* extraHeaders,
               size_t maxBytes,
               int connectTimeoutMs,
               int recvTimeoutMs) {
    HttpHandle session(nullptr, WinHttpCloseHandle);
    HttpHandle conn(nullptr, WinHttpCloseHandle);
    HttpHandle req(nullptr, WinHttpCloseHandle);
    if (!openGetRequest(url, userAgent, extraHeaders, connectTimeoutMs, recvTimeoutMs,
                        session, conn, req, error)) {
        return false;
    }
    body.clear();
    char buf[8192];
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(req.get(), buf, sizeof(buf), &read)) {
            error = "Download interrupted";
            return false;
        }
        if (read == 0) break;
        if (body.size() + read > maxBytes) {
            error = "Response exceeds size limit";
            return false;
        }
        body.append(buf, read);
    }
    return true;
}

bool downloadFile(const std::wstring& url,
                  const std::wstring& dest,
                  std::string& error,
                  const wchar_t* userAgent,
                  uint64_t maxBytes,
                  int connectTimeoutMs,
                  int recvTimeoutMs,
                  const std::function<void(uint64_t downloaded, uint64_t total)>& onProgress) {
    HttpHandle session(nullptr, WinHttpCloseHandle);
    HttpHandle conn(nullptr, WinHttpCloseHandle);
    HttpHandle req(nullptr, WinHttpCloseHandle);
    if (!openGetRequest(url, userAgent, nullptr, connectTimeoutMs, recvTimeoutMs,
                        session, conn, req, error)) {
        return false;
    }
    uint64_t contentLength = 0;
    {
        wchar_t clBuf[64]{};
        DWORD clBytes = sizeof(clBuf);
        if (WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_CONTENT_LENGTH,
                                WINHTTP_HEADER_NAME_BY_INDEX, clBuf, &clBytes, WINHTTP_NO_HEADER_INDEX)) {
            contentLength = _wcstoui64(clBuf, nullptr, 10);
        }
    }
    std::wstring part = dest + L".part";
    tv::fs::removePath(part);
    tv::fs::removePath(dest);
    {
        HANDLE f = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            error = "Could not create temporary file";
            return false;
        }
        auto closeAndRemove = [&] {
            CloseHandle(f);
            tv::fs::removePath(part);
        };
        char buf[32768];
        DWORD read = 0;
        uint64_t total = 0;
        while (true) {
            if (!WinHttpReadData(req.get(), buf, sizeof(buf), &read)) {
                closeAndRemove();
                error = "Download interrupted";
                return false;
            }
            if (read == 0) break;
            total += read;
            if (total > maxBytes) {
                closeAndRemove();
                error = "Downloaded file exceeds size limit";
                return false;
            }
            DWORD writtenTotal = 0;
            while (writtenTotal < read) {
                DWORD written = 0;
                if (!WriteFile(f, buf + writtenTotal, read - writtenTotal, &written, nullptr) || written == 0) {
                    closeAndRemove();
                    error = "Disk write failed";
                    return false;
                }
                writtenTotal += written;
            }
            if (onProgress) onProgress(total, contentLength);
        }
        if (total == 0) {
            closeAndRemove();
            error = "Downloaded file is empty";
            return false;
        }
        CloseHandle(f);
    }
    if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        tv::fs::removePath(part);
        error = "Could not finalize downloaded file";
        return false;
    }
    return true;
}

} // namespace tv::http
