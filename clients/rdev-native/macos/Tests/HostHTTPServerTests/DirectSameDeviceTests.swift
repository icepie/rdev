import Darwin
import Foundation
import XCTest
@testable import TailRemote

final class DirectSameDeviceTests: XCTestCase {
    private var root: URL!
    private var server: HostHTTPServer?
    private var runTask: Task<Void, Error>?

    override func tearDown() async throws {
        if let server { await server.stop() }
        runTask?.cancel()
        server = nil
        runTask = nil
        if let root { try? FileManager.default.removeItem(at: root) }
        root = nil
        try await super.tearDown()
    }

    private func unusedPort() throws -> UInt16 {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        XCTAssertGreaterThanOrEqual(fd, 0)
        defer { Darwin.close(fd) }
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        addr.sin_port = 0
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        XCTAssertEqual(bound, 0)
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        let got = withUnsafeMutablePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                getsockname(fd, $0, &len)
            }
        }
        XCTAssertEqual(got, 0)
        return UInt16(bigEndian: addr.sin_port)
    }

    private func request(
        _ path: String,
        method: String = "GET",
        host: String = "127.0.0.1",
        hostHeader: String? = nil,
        headers: [String: String] = [:],
        body: Data = Data(),
        on port: UInt16
    ) throws -> WireResponse {
        let client = try TCPClient(host: host, port: port)
        var lines = ["\(method) \(path) HTTP/1.1", "Host: \(hostHeader ?? "\(host):\(port)")", "Connection: close"]
        for (k, v) in headers { lines.append("\(k): \(v)") }
        if !body.isEmpty { lines.append("Content-Length: \(body.count)") }
        try client.write(lines.joined(separator: "\r\n") + "\r\n\r\n")
        if !body.isEmpty { try client.write(body) }
        return try client.response()
    }

    private func parseJSON(_ data: Data) throws -> [String: Any] {
        let obj = try JSONSerialization.jsonObject(with: data)
        return try XCTUnwrap(obj as? [String: Any])
    }

    @MainActor
    func testHostControllerStatusAndOfferSameDeviceRules() async throws {
        let host = HostController()
        let token = "A3K9M7"
        host.directConfig = DirectNetworkConfig(enabled: true, port: 7444, token: token)
        host.access = TSAccess(url: URL(string: "https://mac.ts.net:7443")!, addresses: ["100.64.0.10"], peers: [])

        // Direct requests from loopback/local forwarders or LAN IPs must not be treated as sameDevice.
        var directPeerIPs = ["127.0.0.1", "127.0.0.2", "::1", "::ffff:127.0.0.1", "::ffff:127.0.0.2", "203.0.113.5"]
        directPeerIPs.append(contentsOf: DirectNetwork.interfaces().map(\.address))

        for ip in directPeerIPs {
            let statusResp = await host.handle(HostRequest(
                method: "GET", path: "/api/status", body: Data(),
                local: false, direct: true, directToken: token,
                clientIP: ip, hostHeader: "example.test:7444"
            ))
            XCTAssertEqual(statusResp.status, 200)
            let statusJSON = try parseJSON(statusResp.body)
            XCTAssertEqual(statusJSON["sameDevice"] as? Bool, false, "Direct sameDevice must be false for \(ip)")
            XCTAssertEqual(statusJSON["localSettings"] as? Bool, false)
            let directObj = try XCTUnwrap(statusJSON["direct"] as? [String: Any])
            XCTAssertNil(directObj["token"])

            let offerResp = await host.handle(HostRequest(
                method: "POST", path: "/api/offer", body: Data("{}".utf8),
                local: false, direct: true, directToken: token,
                clientIP: ip, hostHeader: "example.test:7444"
            ))
            XCTAssertEqual(offerResp.status, 400, "Direct offer from \(ip) should pass sameDevice guard to payload validation")
            XCTAssertEqual(host.media.sessionCount, 0)
        }

        // Direct token authentication (401) remains enforced.
        let badTokenResp = await host.handle(HostRequest(
            method: "POST", path: "/api/offer", body: Data("{}".utf8),
            local: false, direct: true, directToken: "WRONG1",
            clientIP: "127.0.0.2", hostHeader: "127.0.0.1:7444"
        ))
        XCTAssertEqual(badTokenResp.status, 401)

        // Trusted local listener retains sameDevice == true and 409 offer rejection.
        let localStatus = await host.handle(HostRequest(
            method: "GET", path: "/api/status", body: Data(),
            local: true, direct: false, directToken: nil,
            clientIP: "127.0.0.1", hostHeader: "127.0.0.1:17581"
        ))
        XCTAssertEqual(localStatus.status, 200)
        let localStatusJSON = try parseJSON(localStatus.body)
        XCTAssertEqual(localStatusJSON["sameDevice"] as? Bool, true)
        XCTAssertEqual(localStatusJSON["localSettings"] as? Bool, true)

        let localOffer = await host.handle(HostRequest(
            method: "POST", path: "/api/offer", body: Data("{}".utf8),
            local: true, direct: false, directToken: nil,
            clientIP: "127.0.0.1", hostHeader: "127.0.0.1:17581"
        ))
        XCTAssertEqual(localOffer.status, 409)

        // Tailscale requests retain self-vs-remote classification.
        let tsSelf = await host.handle(HostRequest(
            method: "GET", path: "/api/status", body: Data(),
            local: false, direct: false, directToken: nil,
            clientIP: "100.64.0.10", hostHeader: "mac.ts.net:7443"
        ))
        XCTAssertEqual(try parseJSON(tsSelf.body)["sameDevice"] as? Bool, true)

        let tsSelfOffer = await host.handle(HostRequest(
            method: "POST", path: "/api/offer", body: Data("{}".utf8),
            local: false, direct: false, directToken: nil,
            clientIP: "100.64.0.10", hostHeader: "mac.ts.net:7443"
        ))
        XCTAssertEqual(tsSelfOffer.status, 409)

        let tsRemote = await host.handle(HostRequest(
            method: "GET", path: "/api/status", body: Data(),
            local: false, direct: false, directToken: nil,
            clientIP: "100.64.0.99", hostHeader: "mac.ts.net:7443"
        ))
        XCTAssertEqual(try parseJSON(tsRemote.body)["sameDevice"] as? Bool, false)

        let tsRemoteOffer = await host.handle(HostRequest(
            method: "POST", path: "/api/offer", body: Data("{}".utf8),
            local: false, direct: false, directToken: nil,
            clientIP: "100.64.0.99", hostHeader: "mac.ts.net:7443"
        ))
        XCTAssertEqual(tsRemoteOffer.status, 400)
    }

    func testTCPDirectServerAllowsLocalForwarderWhileEnforcingAuthAndLocalSelf() async throws {
        root = FileManager.default.temporaryDirectory.appendingPathComponent("TailRemote-same-device-\(UUID())")
        let webRoot = root.appendingPathComponent("web")
        try FileManager.default.createDirectory(at: webRoot, withIntermediateDirectories: true)
        try Data("<!doctype html><html><head></head><body><script></script></body></html>".utf8)
            .write(to: webRoot.appendingPathComponent("index.html"))

        let directPort = try unusedPort()
        let token = "A3K9M7"
        let host = await MainActor.run { () -> HostController in
            let controller = HostController()
            controller.directConfig = DirectNetworkConfig(enabled: true, port: directPort, token: token)
            return controller
        }

        let srv = HostHTTPServer(
            webRoot: webRoot,
            port: 0,
            handler: { req in await host.handle(req) },
            createUpload: { _, _, _, _, _, _ in throw PlatformError("unused", status: 500) },
            downloadLookup: { _ in nil }
        )
        server = srv
        runTask = Task { try await srv.run() }
        try await srv.waitUntilListening()
        let boundPort = await srv.listeningPort
        let localPort = try XCTUnwrap(boundPort)
        try await srv.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: token))

        // Exercise directPort over loopback TCP with both direct and forwarded Host/Origin authorities.
        for forwardedHost in ["127.0.0.1:\(directPort)", "127.0.0.1:19999"] {
            let unauth = try request("/api/status", hostHeader: forwardedHost, on: directPort)
            XCTAssertEqual(unauth.status, 401)

            let page = try request("/?token=\(token)", hostHeader: forwardedHost, on: directPort)
            XCTAssertEqual(page.status, 200)
            let html = String(decoding: page.body, as: UTF8.self)
            XCTAssertTrue(html.contains("\"sameDevice\":false"), "initial status HTML on direct port should set sameDevice:false")

            let authHeaders = ["Cookie": "tr_direct=\(token)"]
            let statusResp = try request("/api/status", hostHeader: forwardedHost, headers: authHeaders, on: directPort)
            XCTAssertEqual(statusResp.status, 200)
            let statusJSON = try parseJSON(statusResp.body)
            XCTAssertEqual(statusJSON["sameDevice"] as? Bool, false)
            XCTAssertEqual(statusJSON["localSettings"] as? Bool, false)
            let directObj = try XCTUnwrap(statusJSON["direct"] as? [String: Any])
            XCTAssertNil(directObj["token"])

            var badOriginHeaders = authHeaders
            badOriginHeaders["Origin"] = "http://evil.example"
            let badOriginResp = try request(
                "/api/offer",
                method: "POST",
                hostHeader: forwardedHost,
                headers: badOriginHeaders,
                body: Data("{}".utf8),
                on: directPort
            )
            XCTAssertEqual(badOriginResp.status, 403)

            var goodOriginHeaders = authHeaders
            goodOriginHeaders["Origin"] = "http://\(forwardedHost)"
            let offerResp = try request(
                "/api/offer",
                method: "POST",
                hostHeader: forwardedHost,
                headers: goodOriginHeaders,
                body: Data("{}".utf8),
                on: directPort
            )
            XCTAssertEqual(offerResp.status, 400, "direct offer over loopback must pass 409 guard")
        }

        // Local listener retains sameDevice == true and 409 offer rejection.
        let localAuth = [LocalKeyStore.headerName: srv.localKey]
        let localStatus = try request("/api/status", headers: localAuth, on: localPort)
        XCTAssertEqual(localStatus.status, 200)
        XCTAssertEqual(try parseJSON(localStatus.body)["sameDevice"] as? Bool, true)

        var localOfferHeaders = localAuth
        localOfferHeaders["Origin"] = "http://127.0.0.1:\(localPort)"
        let localOffer = try request(
            "/api/offer",
            method: "POST",
            headers: localOfferHeaders,
            body: Data("{}".utf8),
            on: localPort
        )
        XCTAssertEqual(localOffer.status, 409)

        let sessionCount = await MainActor.run { host.media.sessionCount }
        XCTAssertEqual(sessionCount, 0)
    }

    @MainActor
    func testSameDeviceCoexistenceAndCrossDeviceTakeover() async throws {
        let host = HostController()
        let token = "A3K9M7"
        host.directConfig = DirectNetworkConfig(enabled: true, port: 7444, token: token)
        defer { host.media.endDirectViewers() }

        guard let displayID = host.displays.list().first?["id"] as? String else {
            throw XCTSkip("No display available for offer test")
        }
        let sampleSDP = [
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

        func sendOffer(clientIP: String, clientId: String?, sdp: String = sampleSDP) async throws -> HostResponse {
            var payload: [String: Any] = [
                "sdp": sdp,
                "displayID": displayID,
                "fps": 60,
                "audio": false,
                "showCursor": false
            ]
            if let clientId { payload["clientId"] = clientId }
            let body = try JSONSerialization.data(withJSONObject: payload)
            return await host.handle(HostRequest(
                method: "POST", path: "/api/offer", body: body,
                local: false, direct: true, directToken: token,
                clientIP: clientIP, hostHeader: "192.168.1.10:7444"
            ))
        }

        func statsStatus(_ sessionID: String, clientIP: String) async -> Int {
            let resp = await host.handle(HostRequest(
                method: "GET", path: "/api/sessions/\(sessionID)/stats", body: Data(),
                local: false, direct: true, directToken: token,
                clientIP: clientIP, hostHeader: "192.168.1.10:7444"
            ))
            return resp.status
        }

        let a1Resp = try await sendOffer(clientIP: "203.0.113.5", clientId: "device-a-11111111")
        XCTAssertEqual(a1Resp.status, 200)
        let a1ID = try XCTUnwrap(try parseJSON(a1Resp.body)["sessionID"] as? String)

        let a2Resp = try await sendOffer(clientIP: "203.0.113.5", clientId: "device-a-11111111")
        XCTAssertEqual(a2Resp.status, 200)
        let a2ID = try XCTUnwrap(try parseJSON(a2Resp.body)["sessionID"] as? String)
        XCTAssertNotEqual(a1ID, a2ID)
        XCTAssertEqual(host.media.sessionCount, 2)
        let a1Alive = await statsStatus(a1ID, clientIP: "203.0.113.5")
        let a2Alive = await statsStatus(a2ID, clientIP: "203.0.113.5")
        XCTAssertEqual(a1Alive, 200)
        XCTAssertEqual(a2Alive, 200)

        let badB = try await sendOffer(clientIP: "203.0.113.9", clientId: "device-b-22222222", sdp: "invalid-sdp")
        XCTAssertNotEqual(badB.status, 200)
        XCTAssertEqual(host.media.sessionCount, 2)

        let bResp = try await sendOffer(clientIP: "203.0.113.9", clientId: "device-b-22222222")
        XCTAssertEqual(bResp.status, 200)
        let bID = try XCTUnwrap(try parseJSON(bResp.body)["sessionID"] as? String)
        XCTAssertEqual(host.media.sessionCount, 1)
        let a1After = await statsStatus(a1ID, clientIP: "203.0.113.5")
        let a2After = await statsStatus(a2ID, clientIP: "203.0.113.5")
        let bAlive = await statsStatus(bID, clientIP: "203.0.113.9")
        XCTAssertEqual(a1After, 404)
        XCTAssertEqual(a2After, 404)
        XCTAssertEqual(bAlive, 200)

        let legacyResp = try await sendOffer(clientIP: "203.0.113.12", clientId: nil)
        XCTAssertEqual(legacyResp.status, 200)
        let legacyID = try XCTUnwrap(try parseJSON(legacyResp.body)["sessionID"] as? String)
        XCTAssertEqual(host.media.sessionCount, 2)

        let cResp = try await sendOffer(clientIP: "203.0.113.15", clientId: "device-c-33333333")
        XCTAssertEqual(cResp.status, 200)
        let cID = try XCTUnwrap(try parseJSON(cResp.body)["sessionID"] as? String)
        XCTAssertEqual(host.media.sessionCount, 1)
        let bAfter = await statsStatus(bID, clientIP: "203.0.113.9")
        let legacyAfter = await statsStatus(legacyID, clientIP: "203.0.113.12")
        let cAlive = await statsStatus(cID, clientIP: "203.0.113.15")
        XCTAssertEqual(bAfter, 404)
        XCTAssertEqual(legacyAfter, 404)
        XCTAssertEqual(cAlive, 200)
    }
}
