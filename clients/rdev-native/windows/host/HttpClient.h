#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace tv::http {

struct RequestOptions {
    const wchar_t* method = L"GET";
    const wchar_t* path = L"/";
    const wchar_t* headers = nullptr;
    std::string_view body{};
    bool secure = false;
    bool followRedirects = false;
    size_t maxBytes = 2 * 1024 * 1024;
    const wchar_t* responseHeaderName = nullptr;
    std::function<bool()> shouldCancel = nullptr;
};

struct ClientResponse {
    bool transportOk = false;
    bool truncated = false;
    uint32_t status = 0;
    uint32_t winHttpError = 0;
    std::string body;
    std::wstring responseHeader;
};

class Connection {
public:
    Connection() = default;
    Connection(Connection&& other) noexcept;
    Connection& operator=(Connection&& other) noexcept;
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection();

    explicit operator bool() const { return conn_ != nullptr; }
    uint32_t lastError() const { return lastError_; }

    ClientResponse send(const RequestOptions& opts) const;

private:
    friend class Session;
    friend Connection connectDirect(const wchar_t* host, uint16_t port,
                                    int resolveTimeoutMs, int connectTimeoutMs,
                                    int sendTimeoutMs, int recvTimeoutMs,
                                    const wchar_t* userAgent);
    void* ownedSession_ = nullptr;
    void* conn_ = nullptr;
    uint32_t lastError_ = 0;
};

class Session {
public:
    Session() = default;
    explicit Session(bool noProxy,
                     int resolveTimeoutMs = 1500,
                     int connectTimeoutMs = 1500,
                     int sendTimeoutMs = 2000,
                     int recvTimeoutMs = 2000,
                     const wchar_t* userAgent = L"TailRemote");
    Session(Session&& other) noexcept;
    Session& operator=(Session&& other) noexcept;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session();

    explicit operator bool() const { return session_ != nullptr; }
    Connection connect(const wchar_t* host, uint16_t port) const;

private:
    void* session_ = nullptr;
};

Connection connectDirect(const wchar_t* host,
                         uint16_t port,
                         int resolveTimeoutMs = 2000,
                         int connectTimeoutMs = 2000,
                         int sendTimeoutMs = 2000,
                         int recvTimeoutMs = 4000,
                         const wchar_t* userAgent = L"TailRemote");

ClientResponse requestDirect(const wchar_t* host,
                       uint16_t port,
                       const RequestOptions& opts,
                       int resolveTimeoutMs = 2000,
                       int connectTimeoutMs = 2000,
                       int sendTimeoutMs = 2000,
                       int recvTimeoutMs = 4000,
                       const wchar_t* userAgent = L"TailRemote");

bool getString(const std::wstring& url,
               std::string& body,
               std::string& error,
               const wchar_t* userAgent = L"TailRemote/1.0",
               const wchar_t* extraHeaders = L"Accept: application/json\r\nCache-Control: no-cache\r\n",
               size_t maxBytes = 2 * 1024 * 1024,
               int connectTimeoutMs = 10000,
               int recvTimeoutMs = 15000);

bool downloadFile(const std::wstring& url,
                  const std::wstring& dest,
                  std::string& error,
                  const wchar_t* userAgent = L"TailRemote/1.0",
                  uint64_t maxBytes = 256ULL * 1024ULL * 1024ULL,
                  int connectTimeoutMs = 10000,
                  int recvTimeoutMs = 30000,
                  const std::function<void(uint64_t downloaded, uint64_t total)>& onProgress = nullptr);

} // namespace tv::http
