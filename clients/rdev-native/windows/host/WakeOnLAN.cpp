#include "WakeOnLAN.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <ctime>
#include "HttpClient.h"
#include "I18n.h"
#include "Json.h"
#include "SettingsStore.h"
#include "SmallContainers.h"
#include "Tailnet.h"
#else
#include <arpa/inet.h>
#endif

namespace tv::wol {
namespace {

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string_view trimAscii(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

bool isValidMacBytes(const std::array<uint8_t, 6>& b) {
    bool zero = true, ff = true;
    for (uint8_t x : b) {
        if (x != 0x00) zero = false;
        if (x != 0xFF) ff = false;
    }
    return !zero && !ff;
}

#ifdef _WIN32
std::string toLowerAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    std::transform(s.begin(), s.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool isPrivateRFC1918(uint32_t addr) {
    const uint32_t a = addr >> 24, b = (addr >> 16) & 0xFFu;
    return a == 10u || (a == 172u && b >= 16u && b <= 31u) || (a == 192u && b == 168u);
}

bool isExcludedIPv4(uint32_t addr) {
    const uint32_t a = addr >> 24, b = (addr >> 16) & 0xFFu;
    return a == 0u || a == 127u || (a == 169u && b == 254u) ||
           (a == 100u && b >= 64u && b <= 127u) || (a == 198u && (b == 18u || b == 19u));
}

bool isExcludedAdapterText(const std::string& lower) {
    static constexpr const char* kExcluded[] = {
        "tailscale", "wintun", "wireguard", "zerotier", "tap-windows",
        "virtualbox", "vmware", "hyper-v", "vethernet", "loopback",
        "teredo", "isatap", "6to4", "bluetooth"
    };
    for (const char* n : kExcluded) if (lower.find(n) != std::string::npos) return true;
    return false;
}

struct WsaGuard {
    bool active = false;
    WsaGuard() { WSADATA d{}; active = (WSAStartup(MAKEWORD(2, 2), &d) == 0); }
    ~WsaGuard() { if (active) WSACleanup(); }
};

bool relayWakeHttp(const std::string& dns, std::string_view mac, std::string_view broadcast,
                   std::string& viaOut, std::string& errOut) {
    if (dns.empty() || dns.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos) {
        errOut = "Invalid relay host name.";
        return false;
    }
    std::wstring hostW(dns.begin(), dns.end());
    auto bodyDoc = MutJsonDoc::object();
    bodyDoc.root().set("mac", mac);
    if (!broadcast.empty()) bodyDoc.root().set("broadcast", broadcast);
    std::string body = bodyDoc.dump();
    std::wstring headers = L"Origin: https://" + hostW + L":7443\r\nContent-Type: application/json\r\n";

    tv::http::RequestOptions opts;
    opts.method = L"POST";
    opts.path = L"/api/wake";
    opts.headers = headers.c_str();
    opts.body = body;
    opts.secure = true;
    opts.maxBytes = 32768;
    auto resp = tv::http::requestDirect(hostW.c_str(), 7443, opts, 2000, 2000, 3000, 5000);
    if (!resp.transportOk) {
        errOut = "Relay peer did not respond.";
        return false;
    }
    auto parsed = JsonDoc::parse(resp.body);
    if (resp.status != 200) {
        std::string e = parsed.isObject() ? parsed.root().str("error") : std::string();
        errOut = !e.empty() ? std::move(e) : ("Relay peer returned HTTP " + std::to_string(resp.status) + ".");
        return false;
    }
    if (parsed.isObject()) viaOut = parsed.root().str("via");
    return true;
}
#endif

} // namespace

bool parseMac(std::string_view raw, std::array<uint8_t, 6>& out) {
    if (raw.size() != 17) return false;
    std::array<uint8_t, 6> bytes{};
    for (size_t i = 0; i < 6; ++i) {
        if (i > 0 && raw[i * 3 - 1] != ':') return false;
        const int hi = hexNibble(raw[i * 3]), lo = hexNibble(raw[i * 3 + 1]);
        if (hi < 0 || lo < 0) return false;
        bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    if (!isValidMacBytes(bytes)) return false;
    out = bytes;
    return true;
}

std::string formatMac(const std::array<uint8_t, 6>& b) {
    char buf[18]{};
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
    return std::string(buf, 17);
}

std::optional<std::string> normalizeMac(std::string_view raw) {
    std::array<uint8_t, 6> bytes{};
    return parseMac(raw, bytes) ? std::optional<std::string>(formatMac(bytes)) : std::nullopt;
}

bool buildMagicPacket(std::string_view mac, std::array<uint8_t, kMagicPacketLength>& out) {
    std::array<uint8_t, 6> bytes{};
    if (!parseMac(mac, bytes)) return false;
    std::fill_n(out.data(), 6, uint8_t{0xFF});
    for (size_t r = 0; r < 16; ++r) std::memcpy(out.data() + 6 + r * 6, bytes.data(), 6);
    return true;
}

bool parseIPv4(std::string_view ip, uint32_t& outHostOrder) {
    if (ip.empty() || ip.size() > 15) return false;
    char buf[16]{}, norm[INET_ADDRSTRLEN]{};
    std::memcpy(buf, ip.data(), ip.size());
    in_addr addr{};
    if (::inet_pton(AF_INET, buf, &addr) != 1 || !::inet_ntop(AF_INET, &addr, norm, sizeof(norm)) || ip != norm) return false;
    outHostOrder = ntohl(addr.s_addr);
    return true;
}

std::string formatIPv4(uint32_t hostOrder) {
    in_addr addr{};
    addr.s_addr = htonl(hostOrder);
    char buf[INET_ADDRSTRLEN]{};
    return ::inet_ntop(AF_INET, &addr, buf, sizeof(buf)) ? std::string(buf) : std::string();
}

bool isValidBroadcastIPv4(std::string_view ip) {
    uint32_t addr = 0;
    return parseIPv4(ip, addr) && addr != 0u && (addr >> 24) != 127u;
}

bool isAllowedLocalBroadcast(std::string_view ip, const std::vector<LanInterface>& localLans) {
    if (!isValidBroadcastIPv4(ip)) return false;
    if (ip == "255.255.255.255") return true;
    return std::any_of(localLans.begin(), localLans.end(), [&](const LanInterface& l) { return l.broadcast == ip; });
}

bool computeSubnet(uint32_t ipHostOrder, uint8_t prefixLength, uint32_t& networkOut, uint32_t& broadcastOut, std::string& cidrOut) {
    if (prefixLength < 1 || prefixLength > 30) return false;
    const uint32_t mask = ~0u << (32u - prefixLength);
    networkOut = ipHostOrder & mask;
    broadcastOut = networkOut | ~mask;
    cidrOut = formatIPv4(networkOut) + "/" + std::to_string(prefixLength);
    return true;
}

bool parseCIDR(std::string_view cidr, uint32_t& networkOut, uint32_t& maskOut, uint8_t& prefixOut) {
    const size_t slash = cidr.find('/');
    uint32_t ip = 0;
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= cidr.size() || !parseIPv4(cidr.substr(0, slash), ip)) return false;
    unsigned prefix = 0;
    for (char c : cidr.substr(slash + 1)) {
        if (c < '0' || c > '9' || prefix > 30) return false;
        prefix = prefix * 10u + static_cast<unsigned>(c - '0');
    }
    if (prefix < 1 || prefix > 30) return false;
    maskOut = ~0u << (32u - prefix);
    networkOut = ip & maskOut;
    prefixOut = static_cast<uint8_t>(prefix);
    return true;
}

bool ipInSubnet(std::string_view ip, std::string_view cidr) {
    uint32_t addr = 0, net = 0, mask = 0;
    uint8_t prefix = 0;
    return parseIPv4(ip, addr) && parseCIDR(cidr, net, mask, prefix) && (addr & mask) == net;
}

bool subnetsMatch(std::string_view a, std::string_view b) {
    uint32_t netA = 0, maskA = 0, netB = 0, maskB = 0;
    uint8_t prefA = 0, prefB = 0;
    return parseCIDR(a, netA, maskA, prefA) && parseCIDR(b, netB, maskB, prefB) && netA == netB && prefA == prefB;
}

bool matchesSubnet(const std::vector<LanInterface>& interfaces, std::string_view subnet, std::string_view ip) {
    return std::any_of(interfaces.begin(), interfaces.end(), [&](const LanInterface& l) {
        return (!subnet.empty() && ((!l.subnet.empty() && subnetsMatch(l.subnet, subnet)) || ipInSubnet(l.ip, subnet))) ||
               (!ip.empty() && !l.subnet.empty() && ipInSubnet(ip, l.subnet));
    });
}

std::vector<LanInterface> resolveInterfaces(std::string_view query, const CachedPeerWol* cached) {
    query = trimAscii(query);
    if (auto explicitMac = normalizeMac(query)) {
        if (cached) {
            for (const auto& iface : cached->lan) if (iface.mac == *explicitMac) return {iface};
        }
        return {};
    }
    return cached ? cached->lan : std::vector<LanInterface>{};
}

#ifdef _WIN32

std::vector<LanInterface> activeLanInterfaces() {
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 16384;
    std::vector<uint8_t> buf(size);
    ULONG ret = GetAdaptersAddresses(AF_INET, flags, nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &size);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        ret = GetAdaptersAddresses(AF_INET, flags, nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &size);
    }
    if (ret != NO_ERROR) return {};

    struct Ranked { LanInterface iface; int rank; };
    std::vector<Ranked> items;
    for (auto* a = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->PhysicalAddressLength != 6 ||
            a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL) continue;
        std::array<uint8_t, 6> macBytes{};
        std::memcpy(macBytes.data(), a->PhysicalAddress, 6);
        if ((macBytes[0] & 0x01u) != 0u || !isValidMacBytes(macBytes)) continue;
        std::string friendly = a->FriendlyName ? i18n::toUtf8(a->FriendlyName) : "";
        std::string desc = a->Description ? i18n::toUtf8(a->Description) : "";
        if (isExcludedAdapterText(toLowerAscii(friendly)) || isExcludedAdapterText(toLowerAscii(desc))) continue;
        const std::string mac = formatMac(macBytes);
        const bool phys = (a->IfType == IF_TYPE_ETHERNET_CSMACD || a->IfType == IF_TYPE_IEEE80211);
        for (auto* ua = a->FirstUnicastAddress; ua; ua = ua->Next) {
            if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            const uint32_t ipHost = ntohl(reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr)->sin_addr.s_addr);
            uint32_t net = 0, bcast = 0;
            std::string cidr;
            if (isExcludedIPv4(ipHost) || !computeSubnet(ipHost, ua->OnLinkPrefixLength, net, bcast, cidr)) continue;
            std::string ipStr = formatIPv4(ipHost);
            if (std::any_of(items.begin(), items.end(), [&](const Ranked& r) { return r.iface.mac == mac && r.iface.ip == ipStr; })) continue;
            const int rank = (phys ? 0 : 2) + (isPrivateRFC1918(ipHost) ? 0 : 1);
            items.push_back({LanInterface{friendly, mac, std::move(ipStr), formatIPv4(bcast), std::move(cidr)}, rank});
        }
    }
    tv::insertionSort(items.begin(), items.end(), [](const Ranked& x, const Ranked& y) {
        if (x.rank != y.rank) return x.rank < y.rank;
        return x.iface.name != y.iface.name ? x.iface.name < y.iface.name : x.iface.ip < y.iface.ip;
    });
    std::vector<LanInterface> out;
    out.reserve(items.size());
    for (auto& item : items) out.push_back(std::move(item.iface));
    return out;
}

bool sendMagicPacket(std::string_view mac, std::string_view broadcast, std::string* errOut, int* statusOut) {
    auto fail = [&](const char* msg, int status) {
        if (errOut) *errOut = msg;
        if (statusOut) *statusOut = status;
        return false;
    };
    std::array<uint8_t, kMagicPacketLength> packet{};
    if (!buildMagicPacket(mac, packet)) return fail("Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.", 400);

    const auto localLans = activeLanInterfaces();
    std::vector<std::string> targets;
    auto pushUnique = [&](std::string_view ip) {
        if (std::find(targets.begin(), targets.end(), ip) == targets.end()) targets.emplace_back(ip);
    };
    if (!broadcast.empty()) {
        if (!isAllowedLocalBroadcast(broadcast, localLans)) {
            return fail("Broadcast address must match a local LAN broadcast address or 255.255.255.255.", 400);
        }
        pushUnique(broadcast);
    } else {
        for (const auto& l : localLans) pushUnique(l.broadcast);
    }
    pushUnique("255.255.255.255");

    WsaGuard wsa;
    if (!wsa.active) return fail("Winsock initialization failed.", 500);
    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return fail("Could not create UDP socket.", 500);
    BOOL enable = TRUE;
    if (::setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&enable), sizeof(enable)) != 0) {
        ::closesocket(sock);
        return fail("Could not enable UDP broadcast.", 500);
    }
    int sentCount = 0;
    for (const auto& target : targets) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kWolPort);
        if (::inet_pton(AF_INET, target.c_str(), &dst.sin_addr) == 1 &&
            ::sendto(sock, reinterpret_cast<const char*>(packet.data()), static_cast<int>(packet.size()), 0,
                     reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) == static_cast<int>(packet.size())) {
            ++sentCount;
        }
    }
    ::closesocket(sock);
    return sentCount > 0 ? true : fail("Could not send Wake-on-LAN packet.", 500);
}

std::vector<CachedPeerWol> loadCachedPeers() {
    std::vector<CachedPeerWol> out;
    auto doc = settings::read();
    auto map = doc["wolPeers"];
    if (!map.isObject()) return out;
    map.forEachObject([&](std::string_view key, JsonVal val) {
        if (!val.isObject()) return;
        std::string name = val.str("name");
        auto normMac = normalizeMac(val.str("mac"));
        if (name.empty() || !normMac) return;
        CachedPeerWol e{std::string(key), std::move(name), val.str("hostName"), val.str("dns"), val.str("deviceType", "laptop"),
                        *normMac, val.str("ip"), val.str("broadcast"), val.str("subnet"), {}, val.i64("updatedAt", 0)};
        val["lan"].forEachArray([&](JsonVal item) {
            if (!item.isObject()) return;
            auto m = normalizeMac(item.str("mac"));
            std::string ip = item.str("ip"), bcast = item.str("broadcast");
            uint32_t dummy = 0;
            if (m && parseIPv4(ip, dummy) && isValidBroadcastIPv4(bcast)) {
                e.lan.push_back({"", *m, std::move(ip), std::move(bcast), item.str("subnet")});
            }
        });
        uint32_t dummy = 0;
        if (e.lan.empty() && parseIPv4(e.ip, dummy) && isValidBroadcastIPv4(e.broadcast)) {
            e.lan.push_back({"", e.mac, e.ip, e.broadcast, e.subnet});
        }
        out.push_back(std::move(e));
    });
    return out;
}

void cacheOnlinePeers(const std::vector<TailnetPeer>& peers) {
    if (std::none_of(peers.begin(), peers.end(), [](const TailnetPeer& p) { return p.available && !p.lan.empty(); })) return;
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    settings::update([&](MutJsonVal root) {
        auto map = root.ensureObj("wolPeers");
        for (const auto& p : peers) {
            const std::string key = p.id.empty() ? p.dns : p.id;
            if (!p.available || p.lan.empty() || key.empty()) continue;
            const auto& pri = p.lan.front();
            auto entry = map.addObj(key.c_str());
            entry.set("name", p.name.empty() ? p.dns : p.name).set("dns", p.dns)
                 .set("deviceType", p.deviceType.empty() ? "laptop" : p.deviceType)
                 .set("mac", pri.mac).set("ip", pri.ip).set("broadcast", pri.broadcast)
                 .set("subnet", pri.subnet).set("updatedAt", now);
            if (!p.hostName.empty()) {
                entry.set("hostName", p.hostName);
            }
            auto arr = entry.addArr("lan");
            for (const auto& l : p.lan) {
                arr.pushObj().set("mac", l.mac).set("ip", l.ip).set("broadcast", l.broadcast).set("subnet", l.subnet);
            }
        }
    });
}

std::optional<CachedPeerWol> findCachedPeer(std::string_view query) {
    query = trimAscii(query);
    if (query.empty()) return std::nullopt;
    auto peers = loadCachedPeers();
    const std::string lower = toLowerAscii(query);
    const auto normMac = normalizeMac(query);
    int bestRank = 7;
    const CachedPeerWol* best = nullptr;
    for (const auto& p : peers) {
        int rank = 7;
        if (normMac && (p.mac == *normMac || std::any_of(p.lan.begin(), p.lan.end(), [&](const LanInterface& l) { return l.mac == *normMac; }))) rank = 0;
        else if (toLowerAscii(p.id) == lower) rank = 1;
        else if (toLowerAscii(p.name) == lower) rank = 2;
        else if (toLowerAscii(p.dns) == lower) rank = 3;
        else {
            auto dot = p.dns.find('.');
            std::string shortDns = toLowerAscii(dot == std::string::npos ? p.dns : p.dns.substr(0, dot));
            if (!shortDns.empty() && shortDns == lower) rank = 4;
            else if (toLowerAscii(p.name).find(lower) != std::string::npos || toLowerAscii(p.dns).find(lower) != std::string::npos) rank = 5;
        }
        if (rank < bestRank) { bestRank = rank; best = &p; }
    }
    return best ? std::optional<CachedPeerWol>(*best) : std::nullopt;
}

WakeResult wakeInterfaces(const std::vector<LanInterface>& interfaces, std::string_view broadcastOverride,
                          const std::vector<TailnetPeer>& onlinePeers, std::string_view localDeviceName) {
    if (interfaces.empty()) return {false, false, {}, {}, "No cached LAN interfaces available for Wake-on-LAN.", 404};
    if (!broadcastOverride.empty() && !isValidBroadcastIPv4(broadcastOverride)) {
        return {false, false, {}, {}, "Invalid broadcast IPv4 address.", 400};
    }
    const auto localLANs = activeLanInterfaces();
    for (const auto& iface : interfaces) {
        if ((iface.subnet.empty() && iface.ip.empty()) || matchesSubnet(localLANs, iface.subnet, iface.ip)) {
            const std::string_view bcast = !broadcastOverride.empty() ? broadcastOverride : std::string_view(iface.broadcast);
            std::string err;
            int status = 500;
            if (!sendMagicPacket(iface.mac, bcast, &err, &status)) {
                return {false, false, {}, {}, err.empty() ? "Could not send Wake-on-LAN packet." : std::move(err), status};
            }
            return {true, false, iface.mac, localDeviceName.empty() ? "This PC" : std::string(localDeviceName), {}, 200};
        }
    }
    std::string lastErr;
    for (const auto& iface : interfaces) {
        const std::string_view bcast = !broadcastOverride.empty() ? broadcastOverride : std::string_view(iface.broadcast);
        for (const auto& peer : onlinePeers) {
            if (!peer.available || peer.dns.empty() || !matchesSubnet(peer.lan, iface.subnet, iface.ip)) continue;
            std::string via, err;
            if (relayWakeHttp(peer.dns, iface.mac, bcast, via, err)) {
                return {true, true, iface.mac, via.empty() ? (peer.name.empty() ? peer.dns : peer.name) : std::move(via), {}, 200};
            }
            lastErr = std::move(err);
        }
    }
    if (!lastErr.empty()) return {false, false, {}, {}, std::move(lastErr), 502};
    std::string subnets;
    for (size_t i = 0; i < interfaces.size(); ++i) {
        if (i > 0) subnets += ", ";
        subnets += !interfaces[i].subnet.empty() ? interfaces[i].subnet : interfaces[i].ip;
    }
    return {false, false, {}, {}, "Not on " + subnets + " and no online TailRemote peer on that LAN is available to relay Wake-on-LAN.", 409};
}

#endif

} // namespace tv::wol
