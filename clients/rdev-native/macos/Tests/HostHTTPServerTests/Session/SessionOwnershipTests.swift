import Foundation
import XCTest
@testable import TailRemote

final class SessionOwnershipTests: XCTestCase {
    private let sampleSDP = [
        "v=0",
        "o=- 123456789 2 IN IP4 127.0.0.1",
        "s=-",
        "t=0 0",
        "a=group:BUNDLE 0 1",
        "m=video 9 UDP/TLS/RTP/SAVPF 102",
        "c=IN IP4 0.0.0.0",
        "a=rtcp:9 IN IP4 0.0.0.0",
        "a=candidate:1 1 udp 2122260223 127.0.0.1 54321 typ host generation 0",
        "a=ice-ufrag:remufrag",
        "a=ice-pwd:remotepassword1234567890",
        "a=fingerprint:sha-256 11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00",
        "a=setup:actpass",
        "a=mid:0",
        "a=recvonly",
        "a=rtcp-mux",
        "a=rtpmap:102 H264/90000",
        "a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f",
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel",
        "c=IN IP4 0.0.0.0",
        "a=mid:1",
        "a=sctp-port:5000",
        ""
    ].joined(separator: "\r\n")

    private func parseJSON(_ data: Data) throws -> [String: Any] {
        let obj = try JSONSerialization.jsonObject(with: data)
        return try XCTUnwrap(obj as? [String: Any])
    }

    @MainActor
    private func createDirectSession(
        host: HostController,
        token: String,
        displayID: String,
        clientIP: String,
        clientID: String? = "device-a-11111111"
    ) async throws -> String {
        var payload: [String: Any] = [
            "sdp": sampleSDP,
            "displayID": displayID,
            "fps": 60,
            "audio": false,
            "showCursor": false
        ]
        if let clientID { payload["clientId"] = clientID }
        let body = try JSONSerialization.data(withJSONObject: payload)
        let resp = await host.handle(HostRequest(
            method: "POST", path: "/api/offer", body: body,
            local: false, direct: true, directToken: token,
            clientIP: clientIP, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(resp.status, 200)
        return try XCTUnwrap(try parseJSON(resp.body)["sessionID"] as? String)
    }

    @MainActor
    func testRemotePeerCannotAccessOrDeleteAnotherPeersSession() async throws {
        let host = HostController()
        let token = "A3K9M7"
        host.directConfig = DirectNetworkConfig(enabled: true, port: 7444, token: token)
        defer { host.media.endDirectViewers() }

        guard let displayID = host.displays.list().first?["id"] as? String else {
            throw XCTSkip("No display available for offer test")
        }

        let peerA = "203.0.113.5"
        let peerB = "203.0.113.9"
        let sessionID = try await createDirectSession(host: host, token: token, displayID: displayID, clientIP: peerA)
        XCTAssertEqual(host.media.sessionCount, 1)

        let peerBStats = await host.handle(HostRequest(
            method: "GET", path: "/api/sessions/\(sessionID)/stats", body: Data(),
            local: false, direct: true, directToken: token,
            clientIP: peerB, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerBStats.status, 403)

        let peerBStream = await host.handle(HostRequest(
            method: "POST", path: "/api/sessions/\(sessionID)/stream", body: Data("{\"maxBitrateMbps\":8,\"updateBitrate\":true}".utf8),
            local: false, direct: true, directToken: token,
            clientIP: peerB, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerBStream.status, 403)

        let peerBDisplay = await host.handle(HostRequest(
            method: "POST", path: "/api/sessions/\(sessionID)/display", body: Data("{\"displayId\":\"\(displayID)\"}".utf8),
            local: false, direct: true, directToken: token,
            clientIP: peerB, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerBDisplay.status, 403)

        let peerBAudio = await host.handle(HostRequest(
            method: "POST", path: "/api/sessions/\(sessionID)/audio", body: Data("{\"sdp\":\"v=0\"}".utf8),
            local: false, direct: true, directToken: token,
            clientIP: peerB, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerBAudio.status, 403)

        let peerBDelete = await host.handle(HostRequest(
            method: "DELETE", path: "/api/sessions/\(sessionID)", body: Data(),
            local: false, direct: true, directToken: token,
            clientIP: peerB, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerBDelete.status, 403)

        let nilCallerDelete = await host.handle(HostRequest(
            method: "DELETE", path: "/api/sessions/\(sessionID)", body: Data(),
            local: false, direct: true, directToken: token,
            clientIP: nil, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(nilCallerDelete.status, 403)

        let crossTransportStats = await host.handle(HostRequest(
            method: "GET", path: "/api/sessions/\(sessionID)/stats", body: Data(),
            local: false, direct: false, directToken: nil,
            clientIP: peerA, hostHeader: "mac.ts.net:7443"
        ))
        XCTAssertEqual(crossTransportStats.status, 403)

        XCTAssertEqual(host.media.sessionCount, 1)

        let peerAStats = await host.handle(HostRequest(
            method: "GET", path: "/api/sessions/\(sessionID)/stats", body: Data(),
            local: false, direct: true, directToken: token,
            clientIP: peerA, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerAStats.status, 200)

        let peerAMappedStream = await host.handle(HostRequest(
            method: "POST", path: "/api/sessions/\(sessionID)/stream", body: Data("{\"maxBitrateMbps\":8,\"updateBitrate\":true}".utf8),
            local: false, direct: true, directToken: token,
            clientIP: "::ffff:\(peerA)", hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerAMappedStream.status, 200)

        let peerADelete = await host.handle(HostRequest(
            method: "DELETE", path: "/api/sessions/\(sessionID)", body: Data(),
            local: false, direct: true, directToken: token,
            clientIP: peerA, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(peerADelete.status, 200)
        XCTAssertEqual(host.media.sessionCount, 0)

        let missingStats = await host.handle(HostRequest(
            method: "GET", path: "/api/sessions/\(sessionID)/stats", body: Data(),
            local: false, direct: true, directToken: token,
            clientIP: peerB, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(missingStats.status, 404)
    }

    @MainActor
    func testSameDeviceMultiWindowAndLocalManagementRemainAllowed() async throws {
        let host = HostController()
        let token = "A3K9M7"
        host.directConfig = DirectNetworkConfig(enabled: true, port: 7444, token: token)
        defer { host.media.endDirectViewers() }

        guard let displayID = host.displays.list().first?["id"] as? String else {
            throw XCTSkip("No display available for offer test")
        }

        let peerA = "203.0.113.5"
        let firstID = try await createDirectSession(host: host, token: token, displayID: displayID, clientIP: peerA)
        let secondID = try await createDirectSession(host: host, token: token, displayID: displayID, clientIP: "::ffff:\(peerA)")
        XCTAssertEqual(host.media.sessionCount, 2)

        let secondStatsFromIPv4 = await host.handle(HostRequest(
            method: "GET", path: "/api/sessions/\(secondID)/stats", body: Data(),
            local: false, direct: true, directToken: token,
            clientIP: peerA, hostHeader: "192.168.1.10:7444"
        ))
        XCTAssertEqual(secondStatsFromIPv4.status, 200)

        let localStats = await host.handle(HostRequest(
            method: "GET", path: "/api/sessions/\(firstID)/stats", body: Data(),
            local: true, direct: false, directToken: nil,
            clientIP: "127.0.0.1", hostHeader: "127.0.0.1:17581"
        ))
        XCTAssertEqual(localStats.status, 200)

        let localStream = await host.handle(HostRequest(
            method: "POST", path: "/api/sessions/\(firstID)/stream", body: Data("{\"maxBitrateMbps\":8,\"updateBitrate\":true}".utf8),
            local: true, direct: false, directToken: nil,
            clientIP: "127.0.0.1", hostHeader: "127.0.0.1:17581"
        ))
        XCTAssertEqual(localStream.status, 200)

        let localDeleteFirst = await host.handle(HostRequest(
            method: "DELETE", path: "/api/sessions/\(firstID)", body: Data(),
            local: true, direct: false, directToken: nil,
            clientIP: "127.0.0.1", hostHeader: "127.0.0.1:17581"
        ))
        XCTAssertEqual(localDeleteFirst.status, 200)
        XCTAssertEqual(host.media.sessionCount, 1)

        let localDeleteSecond = await host.handle(HostRequest(
            method: "DELETE", path: "/api/sessions/\(secondID)", body: Data(),
            local: true, direct: false, directToken: nil,
            clientIP: nil, hostHeader: "127.0.0.1:17581"
        ))
        XCTAssertEqual(localDeleteSecond.status, 200)
        XCTAssertEqual(host.media.sessionCount, 0)
    }
}
