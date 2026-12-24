#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tv {

struct TailnetPeer;

struct LanInterface {
    std::string name;
    std::string mac;       // Uppercase XX:XX:XX:XX:XX:XX
    std::string ip;        // IPv4
    std::string broadcast; // Directed broadcast IPv4
    std::string subnet;    // CIDR e.g. 192.168.1.0/24

    bool operator==(const LanInterface&) const = default;
};

struct CachedPeerWol {
    std::string id;
    std::string name;
    std::string hostName;
    std::string dns;
    std::string deviceType;
    std::string mac;
    std::string ip;
    std::string broadcast;
    std::string subnet;
    std::vector<LanInterface> lan;
    int64_t updatedAt = 0;
};

struct WakeResult {
    bool ok = false;
    bool relayed = false;
    std::string mac;
    std::string via;
    std::string error;
    int httpStatus = 200;
};

namespace wol {

constexpr size_t kMagicPacketLength = 102;
constexpr uint16_t kWolPort = 9;

// Pure helpers (no Win32 dependency; unit-testable on any platform)
bool parseMac(std::string_view raw, std::array<uint8_t, 6>& out);
std::string formatMac(const std::array<uint8_t, 6>& bytes);
std::optional<std::string> normalizeMac(std::string_view raw);
bool buildMagicPacket(std::string_view mac, std::array<uint8_t, kMagicPacketLength>& out);

bool parseIPv4(std::string_view ip, uint32_t& outHostOrder);
std::string formatIPv4(uint32_t hostOrder);
bool isValidBroadcastIPv4(std::string_view ip);
bool isAllowedLocalBroadcast(std::string_view ip, const std::vector<LanInterface>& localLans);
bool computeSubnet(uint32_t ipHostOrder, uint8_t prefixLength, uint32_t& networkOut, uint32_t& broadcastOut, std::string& cidrOut);
bool parseCIDR(std::string_view cidr, uint32_t& networkOut, uint32_t& maskOut, uint8_t& prefixOut);
bool ipInSubnet(std::string_view ip, std::string_view cidr);
bool subnetsMatch(std::string_view a, std::string_view b);
bool matchesSubnet(const std::vector<LanInterface>& interfaces, std::string_view subnet, std::string_view ip = {});
std::vector<LanInterface> resolveInterfaces(std::string_view query, const CachedPeerWol* cached);

#ifdef _WIN32
std::vector<LanInterface> activeLanInterfaces();
bool sendMagicPacket(std::string_view mac, std::string_view broadcast, std::string* errOut = nullptr, int* statusOut = nullptr);

std::vector<CachedPeerWol> loadCachedPeers();
void cacheOnlinePeers(const std::vector<TailnetPeer>& peers);
std::optional<CachedPeerWol> findCachedPeer(std::string_view query);

WakeResult wakeInterfaces(
    const std::vector<LanInterface>& interfaces,
    std::string_view broadcastOverride,
    const std::vector<TailnetPeer>& onlinePeers,
    std::string_view localDeviceName);
#endif

} // namespace wol
} // namespace tv
