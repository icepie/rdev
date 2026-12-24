#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace tv {

std::vector<std::pair<std::string, std::string>> buildDirectMdnsTxtProperties(
    const std::string& displayName,
    const std::string& hostIP,
    uint16_t port,
    const std::string& scheme = "http",
    const std::string& url = {});

std::wstring buildDirectMdnsInstanceName(const std::string& displayName);

class DirectMdnsAdvertiser {
public:
    DirectMdnsAdvertiser();
    ~DirectMdnsAdvertiser();

    DirectMdnsAdvertiser(const DirectMdnsAdvertiser&) = delete;
    DirectMdnsAdvertiser& operator=(const DirectMdnsAdvertiser&) = delete;

    bool start(const std::string& displayName,
               const std::string& hostIP,
               uint16_t port,
               const std::string& scheme = "http",
               const std::string& url = {});
    void stop();
    bool isAdvertising() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tv
