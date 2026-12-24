#include "DirectNetwork.h"
#include "I18n.h"
#include "SettingsStore.h"
#include "SmallContainers.h"
#include "Tailnet.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <cstdio>

namespace tv {
namespace {

inline std::string wideToUtf8(std::wstring_view w) { return i18n::toUtf8(w); }

std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool parseIPv4(const std::string& ip, std::array<int, 4>& out) {
    int a = 0, b = 0, c = 0, d = 0;
    char extra = 0;
    if (std::sscanf(ip.c_str(), "%d.%d.%d.%d%c", &a, &b, &c, &d, &extra) != 4) return false;
    if (a < 0 || a > 255 || b < 0 || b > 255 || c < 0 || c > 255 || d < 0 || d > 255) return false;
    out = {a, b, c, d};
    return true;
}

std::string stripPort(const std::string& authority) {
    if (authority.empty()) return {};
    if (authority.front() == '[') {
        auto end = authority.find(']');
        return end != std::string::npos ? authority.substr(1, end - 1) : authority;
    }
    auto colon = authority.rfind(':');
    return colon != std::string::npos ? authority.substr(0, colon) : authority;
}

std::string classifyInterface(const std::string& ip, const std::string& friendlyName, ULONG ifType) {
    std::array<int, 4> parts{};
    const auto lowerName = toLower(friendlyName);
    const bool looksVpn = ifType == IF_TYPE_TUNNEL ||
                          lowerName.find("tailscale") != std::string::npos ||
                          lowerName.find("wireguard") != std::string::npos ||
                          lowerName.find("zerotier") != std::string::npos ||
                          lowerName.find("vpn") != std::string::npos ||
                          lowerName.starts_with("utun") ||
                          lowerName.starts_with("wg") ||
                          lowerName.starts_with("zt");
    if (parseIPv4(ip, parts)) {
        if (parts[0] == 100 && parts[1] >= 64 && parts[1] <= 127) return "VPN";
        if (looksVpn) return "VPN";
        if (parts[0] == 192 && parts[1] == 168) return "LAN";
        if (parts[0] == 10 || (parts[0] == 172 && parts[1] >= 16 && parts[1] <= 31)) {
            if (ifType == IF_TYPE_ETHERNET_CSMACD || ifType == IF_TYPE_IEEE80211) return "LAN";
            return "Private";
        }
    }
    return friendlyName.empty() ? "Network" : friendlyName;
}

} // namespace

bool isLinkLocalDirectIPv4(std::string_view ip) {
    return ip.starts_with("169.254.");
}

bool isExcludedDirectIPv4(std::string_view ip) {
    return ip.starts_with("127.") ||
           isLinkLocalDirectIPv4(ip) ||
           ip.starts_with("198.18.") ||
           ip.starts_with("198.19.");
}

int directInterfaceRank(const DirectInterface& item, uint32_t ifType, bool isHardware, bool hasGateway) {
    const bool physicalLan = isHardware &&
                             (ifType == IF_TYPE_ETHERNET_CSMACD || ifType == IF_TYPE_IEEE80211);
    if (item.label.starts_with("LAN")) {
        if (physicalLan) return hasGateway ? 0 : 1;
        return hasGateway ? 2 : 3;
    }
    if (item.label.starts_with("VPN")) return 4;
    if (item.label.starts_with("Private")) return 5;
    return 6;
}

bool isValidDirectPort(int port) {
    return port >= 1024 && port <= 65535 && port != 7443 && port != 17581;
}

static constexpr char kCrockfordAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
static constexpr size_t kShortDirectTokenLen = 6;

std::string generateDirectToken(std::string* err) {
    uint8_t bytes[kShortDirectTokenLen]{};
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        if (err) *err = "Failed to generate random token";
        return {};
    }
    std::string out;
    out.reserve(kShortDirectTokenLen);
    for (uint8_t b : bytes) {
        out.push_back(kCrockfordAlphabet[b & 31]);
    }
    return out;
}

bool isShortDirectToken(std::string_view token) {
    if (token.size() != kShortDirectTokenLen) return false;
    for (char c : token) {
        bool found = false;
        for (size_t i = 0; i < 32; ++i) {
            if (kCrockfordAlphabet[i] == c) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

std::string normalizeShortDirectCandidate(std::string_view candidate) {
    std::string out;
    out.reserve(candidate.size());
    for (unsigned char raw : candidate) {
        if (raw == ' ' || raw == '\t' || raw == '\r' || raw == '\n' || raw == '-') continue;
        unsigned char c = raw;
        if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 32);
        if (c == 'O') c = '0';
        else if (c == 'I' || c == 'L') c = '1';
        out.push_back(static_cast<char>(c));
    }
    return out;
}

bool directTokenMatches(std::string_view candidate, std::string_view expected) {
    if (isShortDirectToken(expected)) {
        return constantTimeEqual(normalizeShortDirectCandidate(candidate), expected);
    }
    return constantTimeEqual(candidate, expected);
}

bool constantTimeEqual(std::string_view a, std::string_view b) {
    if (a.empty() || a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    return diff == 0;
}

DirectConfig parseDirectConfig(JsonVal root, bool tailscaleInstalled) {
    DirectConfig cfg;
    auto sub = root["directNetwork"];
    if (!sub.isObject() || !sub["enabled"].isBool()) {
        cfg.enabled = !tailscaleInstalled;
        return cfg;
    }
    cfg.enabled = sub.boolean("enabled", false);
    int port = sub.i32("port", int(DirectConfig::kDefaultPort));
    cfg.port = isValidDirectPort(port) ? static_cast<uint16_t>(port) : DirectConfig::kDefaultPort;
    cfg.token = sub.str("token");
    return cfg;
}

DirectConfig loadDirectConfig() {
    auto doc = settings::read();
    return parseDirectConfig(doc.root(), isTailscaleInstalled());
}

bool saveDirectConfig(const DirectConfig& cfg, std::string* err) {
    return settings::update([&](MutJsonVal root) {
        auto sub = root.addObj("directNetwork");
        sub.set("enabled", cfg.enabled)
           .set("port", cfg.port)
           .set("token", cfg.token);
    }, err);
}

namespace {

struct DirectInterfaceLists {
    std::vector<DirectInterface> active;
    std::vector<DirectInterface> linkLocal;
};

DirectInterfaceLists enumerateDirectInterfaces(bool collectLinkLocal) {
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                  GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG size = 16384;
    std::vector<uint8_t> buf(size);
    ULONG ret = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                     reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &size);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        ret = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                   reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &size);
    }
    if (ret != NO_ERROR) return {};

    struct Ranked {
        DirectInterface iface;
        int rank;
    };
    std::vector<Ranked> items;
    std::vector<Ranked> linkLocalItems;
    std::vector<std::string> seen;

    for (auto* adapter = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
         adapter != nullptr;
         adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) continue;
        if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        const bool hasGateway = adapter->FirstGatewayAddress != nullptr;
        bool isHardware = false;
        if (adapter->IfType == IF_TYPE_ETHERNET_CSMACD || adapter->IfType == IF_TYPE_IEEE80211) {
            MIB_IF_ROW2 row{};
            row.InterfaceLuid = adapter->Luid;
            if (GetIfEntry2(&row) == NO_ERROR) {
                isHardware = row.InterfaceAndOperStatusFlags.HardwareInterface != 0;
            }
        }

        std::string friendly = adapter->FriendlyName ? wideToUtf8(adapter->FriendlyName) : "";
        for (auto* ua = adapter->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sin = reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr);
            char ipBuf[INET_ADDRSTRLEN]{};
            if (!InetNtopA(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf))) continue;
            std::string ip(ipBuf);
            const bool linkLocal = isLinkLocalDirectIPv4(ip);
            if (!linkLocal && isExcludedDirectIPv4(ip)) continue;
            if (linkLocal && !collectLinkLocal) continue;
            if (!insertUnique(seen, ip)) continue;

            std::string kind = classifyInterface(ip, friendly, adapter->IfType);
            DirectInterface entry{friendly.empty() ? ip : friendly, ip, kind + " \xC2\xB7 " + ip};
            if (linkLocal) {
                const bool physical = isHardware &&
                    (adapter->IfType == IF_TYPE_ETHERNET_CSMACD || adapter->IfType == IF_TYPE_IEEE80211);
                linkLocalItems.push_back({std::move(entry), physical ? 0 : 1});
            } else {
                int rank = directInterfaceRank(entry, adapter->IfType, isHardware, hasGateway);
                items.push_back({std::move(entry), rank});
            }
        }
    }

    auto sortRanked = [](std::vector<Ranked>& list) {
        insertionSort(list.begin(), list.end(), [](const Ranked& a, const Ranked& b) {
            if (a.rank != b.rank) return a.rank < b.rank;
            if (a.iface.name != b.iface.name) return a.iface.name < b.iface.name;
            return a.iface.address < b.iface.address;
        });
    };
    sortRanked(items);
    sortRanked(linkLocalItems);

    DirectInterfaceLists out;
    out.active.reserve(items.size());
    for (auto& item : items) out.active.push_back(std::move(item.iface));
    out.linkLocal.reserve(linkLocalItems.size());
    for (auto& item : linkLocalItems) out.linkLocal.push_back(std::move(item.iface));
    return out;
}

} // namespace

std::vector<DirectInterface> listDirectInterfaces() {
    return enumerateDirectInterfaces(false).active;
}

static std::string normalizeMappedIPv4(const std::string& raw) {
    std::string value = raw;
    if (value.size() >= 2 && value.front() == '[' && value.back() == ']') {
        value = value.substr(1, value.size() - 2);
    }
    if (value.size() > 7 && value[0] == ':' && value[1] == ':' && value[6] == ':') {
        auto lower = [](unsigned char c) -> char {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
        };
        if (lower(static_cast<unsigned char>(value[2])) == 'f' &&
            lower(static_cast<unsigned char>(value[3])) == 'f' &&
            lower(static_cast<unsigned char>(value[4])) == 'f' &&
            lower(static_cast<unsigned char>(value[5])) == 'f') {
            std::string tail = value.substr(7);
            std::array<int, 4> parts{};
            if (parseIPv4(tail, parts)) return tail;
        }
    }
    return value;
}

std::string resolveDirectHostIP(const std::string& hostHeader,
                                const std::string& clientIP,
                                const std::vector<DirectInterface>& active,
                                const std::vector<DirectInterface>& linkLocal) {
    if (active.empty() && linkLocal.empty()) return {};

    if (!hostHeader.empty()) {
        std::string host = normalizeMappedIPv4(stripPort(hostHeader));
        for (const auto& iface : active) {
            if (iface.address == host) return iface.address;
        }
        if (isLinkLocalDirectIPv4(host)) {
            for (const auto& iface : linkLocal) {
                if (iface.address == host) return iface.address;
            }
        }
    }
    const std::string normalizedClient = clientIP.empty() ? std::string{} : normalizeMappedIPv4(clientIP);
    std::array<int, 4> clientParts{};
    if (!normalizedClient.empty() && parseIPv4(normalizedClient, clientParts)) {
        const bool clientLinkLocal = (clientParts[0] == 169 && clientParts[1] == 254);
        const auto& pool = clientLinkLocal ? linkLocal : active;
        if (!pool.empty()) {
            std::string prefix24 = std::to_string(clientParts[0]) + "." +
                                   std::to_string(clientParts[1]) + "." +
                                   std::to_string(clientParts[2]) + ".";
            for (const auto& iface : pool) {
                if (iface.address.starts_with(prefix24)) return iface.address;
            }
            std::string prefix16 = std::to_string(clientParts[0]) + "." +
                                   std::to_string(clientParts[1]) + ".";
            for (const auto& iface : pool) {
                if (iface.address.starts_with(prefix16)) return iface.address;
            }
        }
    }
    return active.empty() ? std::string{} : active.front().address;
}

std::string resolveDirectHostIP(const std::string& hostHeader, const std::string& clientIP) {
    auto lists = enumerateDirectInterfaces(true);
    return resolveDirectHostIP(hostHeader, clientIP, lists.active, lists.linkLocal);
}

std::string directBaseURL(const std::string& ip, uint16_t port) {
    return "http://" + ip + ":" + std::to_string(port);
}

std::string directShareURL(const std::string& ip, uint16_t port, const std::string& token) {
    if (isShortDirectToken(token)) {
        return "http://" + ip + ":" + std::to_string(port) + "/t/" + token;
    }
    return "http://" + ip + ":" + std::to_string(port) + "/?token=" + token;
}

std::string directQRURL(const std::string& ip, uint16_t port, const std::string& token) {
    if (isShortDirectToken(token)) {
        return "HTTP://" + ip + ":" + std::to_string(port) + "/T/" + token;
    }
    return directShareURL(ip, port, token);
}

void writeDirectStatus(MutJsonVal payload, const DirectConfig& cfg, const std::string& error, bool includeToken) {
    auto ifaces = listDirectInterfaces();
    payload.set("enabled", cfg.enabled).set("port", cfg.port);
    auto addresses = payload.addArr("addresses");
    std::vector<std::string> shareUrls;
    for (const auto& iface : ifaces) {
        auto row = addresses.pushObj();
        row.set("interface", iface.name)
           .set("address", iface.address)
           .set("label", iface.label)
           .set("url", directBaseURL(iface.address, cfg.port));
        if (includeToken && !cfg.token.empty()) {
            auto share = directShareURL(iface.address, cfg.port, cfg.token);
            row.set("shareUrl", share);
            row.set("qrUrl", directQRURL(iface.address, cfg.port, cfg.token));
            shareUrls.push_back(std::move(share));
        }
    }
    if (!error.empty()) payload.set("error", error);
    if (includeToken && !cfg.token.empty()) {
        payload.set("token", cfg.token);
        auto urls = payload.addArr("urls");
        for (const auto& u : shareUrls) urls.push(u);
    }
}

MutJsonDoc directStatusDoc(const DirectConfig& cfg, const std::string& error, bool includeToken) {
    auto doc = MutJsonDoc::object();
    writeDirectStatus(doc.root(), cfg, error, includeToken);
    return doc;
}

} // namespace tv
