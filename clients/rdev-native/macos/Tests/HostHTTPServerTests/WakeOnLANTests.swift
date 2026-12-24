import Foundation
import XCTest
@testable import TailRemote

final class WakeOnLANTests: XCTestCase {
    func testMagicPacketExact102ByteFormat() {
        let mac = "aa:bb:cc:11:22:33"
        let packet = WakeOnLAN.magicPacket(mac: mac)
        XCTAssertNotNil(packet)
        guard let packet else { return }

        XCTAssertEqual(packet.count, 102)
        // First 6 bytes must be 0xFF
        XCTAssertEqual(Array(packet[0..<6]), [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])

        let expectedMAC: [UInt8] = [0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33]
        for repetition in 0..<16 {
            let start = 6 + repetition * 6
            XCTAssertEqual(Array(packet[start..<(start + 6)]), expectedMAC, "Mismatch at repetition \(repetition)")
        }
    }

    func testMACParsingAndStrictValidation() {
        XCTAssertEqual(WakeOnLAN.normalizeMAC("00:11:22:aa:bb:cc"), "00:11:22:AA:BB:CC")
        XCTAssertEqual(WakeOnLAN.parseMAC("DE:AD:BE:EF:01:23"), [0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x23])

        // Reject non-colon separators, wrong length, invalid hex, all-zero, broadcast
        XCTAssertNil(WakeOnLAN.parseMAC("AA-BB-CC-DD-EE-FF"))
        XCTAssertNil(WakeOnLAN.parseMAC("AABBCCDDEEFF"))
        XCTAssertNil(WakeOnLAN.parseMAC("AA:BB:CC:DD:EE"))
        XCTAssertNil(WakeOnLAN.parseMAC("AA:BB:CC:DD:EE:FF:00"))
        XCTAssertNil(WakeOnLAN.parseMAC("GG:11:22:33:44:55"))
        XCTAssertNil(WakeOnLAN.parseMAC("00:00:00:00:00:00"))
        XCTAssertNil(WakeOnLAN.parseMAC("FF:FF:FF:FF:FF:FF"))
        XCTAssertNil(WakeOnLAN.parseMAC("ff:ff:ff:ff:ff:ff"))
        XCTAssertNil(WakeOnLAN.parseMAC(" AA:BB:CC:DD:EE:FF"))
        XCTAssertNil(WakeOnLAN.magicPacket(mac: "invalid"))
    }

    func testSubnetComputationAndMatching() {
        let ip = WakeOnLAN.parseIPv4("192.168.1.42")!
        let mask24 = WakeOnLAN.parseIPv4("255.255.255.0")!
        let sub24 = WakeOnLAN.computeSubnet(ip: ip, mask: mask24)
        XCTAssertNotNil(sub24)
        XCTAssertEqual(sub24?.cidr, "192.168.1.0/24")
        XCTAssertEqual(WakeOnLAN.formatIPv4(sub24!.broadcast), "192.168.1.255")

        let ip25 = WakeOnLAN.parseIPv4("10.0.4.130")!
        let mask25 = WakeOnLAN.parseIPv4("255.255.255.128")!
        let sub25 = WakeOnLAN.computeSubnet(ip: ip25, mask: mask25)
        XCTAssertEqual(sub25?.cidr, "10.0.4.128/25")
        XCTAssertEqual(WakeOnLAN.formatIPv4(sub25!.broadcast), "10.0.4.255")

        // Invalid masks: /32, /31, /0, non-contiguous
        XCTAssertNil(WakeOnLAN.computeSubnet(ip: ip, mask: 0xFFFFFFFF))
        XCTAssertNil(WakeOnLAN.computeSubnet(ip: ip, mask: 0xFFFFFFFE))
        XCTAssertNil(WakeOnLAN.computeSubnet(ip: ip, mask: 0x00000000))
        XCTAssertNil(WakeOnLAN.computeSubnet(ip: ip, mask: 0xFF00FF00))

        XCTAssertTrue(WakeOnLAN.ipInSubnet("192.168.1.99", cidr: "192.168.1.0/24"))
        XCTAssertFalse(WakeOnLAN.ipInSubnet("192.168.2.99", cidr: "192.168.1.0/24"))
        XCTAssertTrue(WakeOnLAN.subnetsMatch("192.168.1.0/24", "192.168.1.50/24"))
        XCTAssertFalse(WakeOnLAN.subnetsMatch("192.168.1.0/24", "192.168.1.0/16"))

        XCTAssertTrue(WakeOnLAN.isValidBroadcastIPv4("192.168.1.255"))
        XCTAssertTrue(WakeOnLAN.isValidBroadcastIPv4("255.255.255.255"))
        XCTAssertFalse(WakeOnLAN.isValidBroadcastIPv4("127.0.0.1"))
        XCTAssertFalse(WakeOnLAN.isValidBroadcastIPv4("0.0.0.0"))
        XCTAssertFalse(WakeOnLAN.isValidBroadcastIPv4("not-an-ip"))
    }

    func testPeerCachingAndLookupRoundTrip() {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("wol-test-\(UUID().uuidString)")
        let url = dir.appendingPathComponent("settings.json")
        defer { try? FileManager.default.removeItem(at: dir) }

        let lan = LANInterface(name: "en0", mac: "10:20:30:40:50:60", ip: "192.168.50.10", broadcast: "192.168.50.255", subnet: "192.168.50.0/24")
        let peer = DesktopPeer(
            id: "node-studio",
            name: "Mac Studio",
            available: true,
            deviceType: "desktop",
            url: URL(string: "https://mac-studio.tailnet.ts.net:7443"),
            lan: [lan]
        )
        WakeOnLAN.cacheOnlinePeers([peer], to: url)

        let loaded = WakeOnLAN.loadCachedPeers(from: url)
        XCTAssertEqual(loaded["node-studio"]?.mac, "10:20:30:40:50:60")
        XCTAssertEqual(loaded["node-studio"]?.broadcast, "192.168.50.255")
        XCTAssertEqual(loaded["node-studio"]?.subnet, "192.168.50.0/24")

        XCTAssertEqual(WakeOnLAN.findCachedPeer(matching: "Mac Studio", from: url)?.id, "node-studio")
        XCTAssertEqual(WakeOnLAN.findCachedPeer(matching: "mac-studio", from: url)?.id, "node-studio")
        XCTAssertEqual(WakeOnLAN.findCachedPeer(matching: "10:20:30:40:50:60", from: url)?.id, "node-studio")
        XCTAssertNil(WakeOnLAN.findCachedPeer(matching: "nonexistent", from: url))
    }

    func testWakeRoutingLocalVsRelay() async throws {
        let homeLAN = LANInterface(name: "en0", mac: "AA:11:22:33:44:55", ip: "192.168.1.10", broadcast: "192.168.1.255", subnet: "192.168.1.0/24")
        let remoteLAN = LANInterface(name: "en0", mac: "BB:11:22:33:44:55", ip: "10.99.0.5", broadcast: "10.99.0.255", subnet: "10.99.0.0/24")
        let relayPeer = DesktopPeer(
            id: "node-mini",
            name: "Mac mini",
            available: true,
            url: URL(string: "https://mac-mini.tailnet.ts.net:7443"),
            lan: [LANInterface(name: "en0", mac: "CC:11:22:33:44:55", ip: "192.168.1.20", broadcast: "192.168.1.255", subnet: "192.168.1.0/24")]
        )

        // 1. Same subnet -> sends locally, does not relay
        var sentLocal: (String, String?)?
        var relayed = false
        let localRes = try WakeOnLAN.wake(
            mac: "12:34:56:78:9a:bc",
            broadcast: "192.168.1.255",
            subnet: "192.168.1.0/24",
            onlinePeers: [relayPeer],
            localDeviceName: "MacBook Pro",
            localLANs: [homeLAN],
            localSender: { mac, bcast in sentLocal = (mac, bcast) },
            relaySender: { _, _, _ in relayed = true; return "Mac mini" }
        )
        XCTAssertEqual(localRes, WakeResult(mac: "12:34:56:78:9A:BC", via: "MacBook Pro", relayed: false))
        XCTAssertEqual(sentLocal?.0, "12:34:56:78:9A:BC")
        XCTAssertEqual(sentLocal?.1, "192.168.1.255")
        XCTAssertFalse(relayed)

        // 2. Different subnet -> relays over Tailscale HTTPS to online peer on target LAN
        sentLocal = nil
        var relayTargetURL: URL?
        let relayRes = try WakeOnLAN.wake(
            mac: "12:34:56:78:9a:bc",
            broadcast: "192.168.1.255",
            subnet: "192.168.1.0/24",
            onlinePeers: [relayPeer],
            localDeviceName: "MacBook Pro",
            localLANs: [remoteLAN],
            localSender: { mac, bcast in sentLocal = (mac, bcast) },
            relaySender: { url, mac, bcast in
                relayTargetURL = url
                XCTAssertEqual(mac, "12:34:56:78:9A:BC")
                XCTAssertEqual(bcast, "192.168.1.255")
                return "Mac mini"
            }
        )
        XCTAssertNil(sentLocal)
        XCTAssertEqual(relayTargetURL?.absoluteString, "https://mac-mini.tailnet.ts.net:7443")
        XCTAssertEqual(relayRes, WakeResult(mac: "12:34:56:78:9A:BC", via: "Mac mini", relayed: true))

        // 3. Different subnet with no relay peer -> throws 409
        do {
            _ = try WakeOnLAN.wake(
                mac: "12:34:56:78:9a:bc",
                broadcast: "192.168.1.255",
                subnet: "192.168.1.0/24",
                onlinePeers: [],
                localDeviceName: "MacBook Pro",
                localLANs: [remoteLAN],
                localSender: { _, _ in XCTFail("Should not send locally on mismatched subnet") },
                relaySender: { _, _, _ in XCTFail("Should not relay without candidate"); return "" }
            )
            XCTFail("Expected relay unavailable error")
        } catch let err as PlatformError {
            XCTAssertEqual(err.status, 409)
        }
    }

    @MainActor
    func testWakeEndpointRejectsDirectNetworkAndInvalidInput() async {
        let host = HostController()
        let directReq = HostRequest(
            method: "POST",
            path: "/api/wake",
            body: Data("{\"mac\":\"AA:BB:CC:DD:EE:01\"}".utf8),
            local: false,
            direct: true,
            directToken: "tok",
            clientIP: "192.168.1.50",
            hostHeader: "192.168.1.10:7444"
        )
        let directResp = await host.handle(directReq)
        XCTAssertEqual(directResp.status, 403)

        let badMacReq = HostRequest(
            method: "POST",
            path: "/api/wake",
            body: Data("{\"mac\":\"AA-BB-CC-DD-EE-01\"}".utf8),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581"
        )
        let badMacResp = await host.handle(badMacReq)
        XCTAssertEqual(badMacResp.status, 400)

        let badBcastReq = HostRequest(
            method: "POST",
            path: "/api/wake",
            body: Data("{\"mac\":\"AA:BB:CC:DD:EE:01\",\"broadcast\":\"127.0.0.1\"}".utf8),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581"
        )
        let badBcastResp = await host.handle(badBcastReq)
        XCTAssertEqual(badBcastResp.status, 400)

        // Arbitrary public/unicast IP must be rejected with 400 (no arbitrary UDP send)
        let publicIPReq = HostRequest(
            method: "POST",
            path: "/api/wake",
            body: Data("{\"mac\":\"AA:BB:CC:DD:EE:01\",\"broadcast\":\"8.8.8.8\"}".utf8),
            local: false,
            direct: false,
            directToken: nil,
            clientIP: "100.64.0.2",
            hostHeader: "host.ts.net:7443"
        )
        let publicIPResp = await host.handle(publicIPReq)
        XCTAssertEqual(publicIPResp.status, 400)
    }

    func testAllowedLocalBroadcastRejectsUnicastAndForeignBroadcasts() {
        let localLAN = [
            LANInterface(name: "en0", mac: "AA:11:22:33:44:55", ip: "192.168.1.10", broadcast: "192.168.1.255", subnet: "192.168.1.0/24")
        ]
        XCTAssertTrue(WakeOnLAN.isAllowedLocalBroadcast("192.168.1.255", localLANs: localLAN))
        XCTAssertTrue(WakeOnLAN.isAllowedLocalBroadcast("255.255.255.255", localLANs: localLAN))
        XCTAssertFalse(WakeOnLAN.isAllowedLocalBroadcast("8.8.8.8", localLANs: localLAN))
        XCTAssertFalse(WakeOnLAN.isAllowedLocalBroadcast("192.168.1.42", localLANs: localLAN))
        XCTAssertFalse(WakeOnLAN.isAllowedLocalBroadcast("10.0.0.255", localLANs: localLAN))
    }

    func testMultiHomedSecondaryMACAndInterfaceSelection() async throws {
        let primaryIface = LANInterface(name: "en0", mac: "11:22:33:44:55:01", ip: "10.0.0.10", broadcast: "10.0.0.255", subnet: "10.0.0.0/24")
        let secondaryIface = LANInterface(name: "en1", mac: "11:22:33:44:55:02", ip: "192.168.2.10", broadcast: "192.168.2.255", subnet: "192.168.2.0/24")
        let cached = CachedPeerWOL(
            id: "node-multi",
            name: "Workstation",
            dns: "workstation.tailnet.ts.net",
            deviceType: "desktop",
            mac: primaryIface.mac,
            ip: primaryIface.ip,
            broadcast: primaryIface.broadcast,
            subnet: primaryIface.subnet,
            lan: [primaryIface, secondaryIface]
        )

        // Explicit secondary MAC must resolve to secondary interface, not primary
        let resolvedExplicit = WakeOnLAN.resolveInterfaces(for: "11:22:33:44:55:02", cached: cached)
        XCTAssertEqual(resolvedExplicit, [secondaryIface])

        // Peer name resolves all cached interfaces and wakes via the reachable secondary LAN
        let resolvedByName = WakeOnLAN.resolveInterfaces(for: "Workstation", cached: cached)
        XCTAssertEqual(resolvedByName.count, 2)

        let localOnSecondary = [
            LANInterface(name: "en0", mac: "AA:BB:CC:DD:EE:01", ip: "192.168.2.50", broadcast: "192.168.2.255", subnet: "192.168.2.0/24")
        ]
        var sentMAC: String?
        var sentBcast: String?
        let res = try WakeOnLAN.wakeInterfaces(
            resolvedByName,
            onlinePeers: [],
            localDeviceName: "Laptop",
            localLANs: localOnSecondary,
            localSender: { mac, bcast in sentMAC = mac; sentBcast = bcast },
            relaySender: { _, _, _ in XCTFail("Should wake locally on secondary LAN"); return "" }
        )
        XCTAssertEqual(res, WakeResult(mac: secondaryIface.mac, via: "Laptop", relayed: false))
        XCTAssertEqual(sentMAC, secondaryIface.mac)
        XCTAssertEqual(sentBcast, secondaryIface.broadcast)
    }

    func testSettingsStoreSerializedUpdatesPreserveConcurrentKeys() {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("wol-rmw-\(UUID().uuidString)")
        let url = dir.appendingPathComponent("settings.json")
        defer { try? FileManager.default.removeItem(at: dir) }

        let group = DispatchGroup()
        let lan = LANInterface(name: "en0", mac: "10:20:30:40:50:60", ip: "192.168.1.10", broadcast: "192.168.1.255", subnet: "192.168.1.0/24")
        let peer = DesktopPeer(id: "node-1", name: "Host1", available: true, lan: [lan])

        for i in 0..<20 {
            group.enter()
            DispatchQueue.global().async {
                if i % 2 == 0 {
                    WakeOnLAN.cacheOnlinePeers([peer], to: url)
                } else {
                    SettingsStore.saveSkippedUpdateVersion("1.2.3", to: url)
                }
                group.leave()
            }
        }
        group.wait()

        XCTAssertEqual(SettingsStore.loadSkippedUpdateVersion(from: url), "1.2.3")
        XCTAssertEqual(WakeOnLAN.loadCachedPeers(from: url)["node-1"]?.mac, "10:20:30:40:50:60")
    }
}
