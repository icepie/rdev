#include "WakeOnLAN.h"
#include <cstdio>
#include <cstdlib>

using namespace tv;
using namespace tv::wol;

static int g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

int main() {
    // 1. Magic packet exact 102-byte format
    {
        std::array<uint8_t, kMagicPacketLength> pkt{};
        CHECK(buildMagicPacket("aa:bb:cc:11:22:33", pkt));
        for (size_t i = 0; i < 6; ++i) CHECK(pkt[i] == 0xFF);
        const std::array<uint8_t, 6> expected{0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33};
        for (size_t r = 0; r < 16; ++r) {
            for (size_t b = 0; b < 6; ++b) {
                CHECK(pkt[6 + r * 6 + b] == expected[b]);
            }
        }
    }

    // 2. MAC parsing & strict validation
    {
        CHECK(normalizeMac("00:11:22:aa:bb:cc") == "00:11:22:AA:BB:CC");
        std::array<uint8_t, 6> out{};
        CHECK(parseMac("DE:AD:BE:EF:01:23", out));
        CHECK(out[0] == 0xDE && out[5] == 0x23);

        CHECK(!parseMac("AA-BB-CC-DD-EE-FF", out));
        CHECK(!parseMac("AABBCCDDEEFF", out));
        CHECK(!parseMac("AA:BB:CC:DD:EE", out));
        CHECK(!parseMac("AA:BB:CC:DD:EE:FF:00", out));
        CHECK(!parseMac("GG:11:22:33:44:55", out));
        CHECK(!parseMac("00:00:00:00:00:00", out));
        CHECK(!parseMac("FF:FF:FF:FF:FF:FF", out));
        CHECK(!parseMac("ff:ff:ff:ff:ff:ff", out));
        CHECK(!parseMac(" AA:BB:CC:DD:EE:FF", out));

        std::array<uint8_t, kMagicPacketLength> pkt{};
        CHECK(!buildMagicPacket("invalid", pkt));
    }

    // 3. IPv4, broadcast, and subnet math
    {
        uint32_t ip = 0, net = 0, bcast = 0;
        std::string cidr;
        CHECK(parseIPv4("192.168.1.42", ip));
        CHECK(computeSubnet(ip, 24, net, bcast, cidr));
        CHECK(cidr == "192.168.1.0/24");
        CHECK(formatIPv4(bcast) == "192.168.1.255");

        CHECK(parseIPv4("10.0.4.130", ip));
        CHECK(computeSubnet(ip, 25, net, bcast, cidr));
        CHECK(cidr == "10.0.4.128/25");
        CHECK(formatIPv4(bcast) == "10.0.4.255");

        CHECK(!computeSubnet(ip, 0, net, bcast, cidr));
        CHECK(!computeSubnet(ip, 31, net, bcast, cidr));
        CHECK(!computeSubnet(ip, 32, net, bcast, cidr));

        CHECK(ipInSubnet("192.168.1.99", "192.168.1.0/24"));
        CHECK(!ipInSubnet("192.168.2.99", "192.168.1.0/24"));
        CHECK(subnetsMatch("192.168.1.0/24", "192.168.1.50/24"));
        CHECK(!subnetsMatch("192.168.1.0/24", "192.168.1.0/16"));

        CHECK(isValidBroadcastIPv4("192.168.1.255"));
        CHECK(isValidBroadcastIPv4("255.255.255.255"));
        CHECK(!isValidBroadcastIPv4("127.0.0.1"));
        CHECK(!isValidBroadcastIPv4("0.0.0.0"));
        CHECK(!isValidBroadcastIPv4("01.2.3.4"));
        CHECK(!isValidBroadcastIPv4("not-an-ip"));

        std::vector<LanInterface> lans{
            LanInterface{"Ethernet", "AA:11:22:33:44:55", "192.168.1.10", "192.168.1.255", "192.168.1.0/24"}
        };
        CHECK(matchesSubnet(lans, "192.168.1.0/24"));
        CHECK(matchesSubnet(lans, "", "192.168.1.77"));
        CHECK(!matchesSubnet(lans, "10.0.0.0/24", "10.0.0.5"));

        // Local broadcast whitelist
        CHECK(isAllowedLocalBroadcast("192.168.1.255", lans));
        CHECK(isAllowedLocalBroadcast("255.255.255.255", lans));
        CHECK(!isAllowedLocalBroadcast("8.8.8.8", lans));
        CHECK(!isAllowedLocalBroadcast("192.168.1.42", lans));
        CHECK(!isAllowedLocalBroadcast("10.0.0.255", lans));

        // Multi-homed explicit secondary MAC resolution
        CachedPeerWol cached;
        cached.id = "node-multi";
        cached.name = "Workstation";
        cached.mac = "11:22:33:44:55:01";
        cached.lan = {
            LanInterface{"Eth0", "11:22:33:44:55:01", "10.0.0.10", "10.0.0.255", "10.0.0.0/24"},
            LanInterface{"Eth1", "11:22:33:44:55:02", "192.168.2.10", "192.168.2.255", "192.168.2.0/24"}
        };
        auto resolvedSec = resolveInterfaces("11:22:33:44:55:02", &cached);
        CHECK(resolvedSec.size() == 1 && resolvedSec[0].mac == "11:22:33:44:55:02" && resolvedSec[0].broadcast == "192.168.2.255");
        auto resolvedAll = resolveInterfaces("Workstation", &cached);
        CHECK(resolvedAll.size() == 2);
    }

    std::printf("test_wake_on_lan: ALL %d CHECKS PASSED\n", g_checks);
    return 0;
}
