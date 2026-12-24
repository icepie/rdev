import CoreImage.CIFilterBuiltins
import Darwin
import Foundation
import XCTest
@testable import TailRemote

final class DirectShortTokenTests: XCTestCase {
    private var root: URL!
    private var server: HostHTTPServer!
    private var runTask: Task<Void, Error>!

    override func setUp() async throws {
        try await super.setUp()
        root = FileManager.default.temporaryDirectory.appendingPathComponent("TailRemote-short-qr-\(UUID())")
        let webRoot = root.appendingPathComponent("web")
        try FileManager.default.createDirectory(at: webRoot, withIntermediateDirectories: true)
        try Data("<!doctype html><html><body>ok</body></html>".utf8).write(to: webRoot.appendingPathComponent("index.html"))

        server = HostHTTPServer(
            webRoot: webRoot,
            port: 0,
            handler: { req in
                try .json(["ok": true, "direct": req.direct, "token": req.directToken ?? ""])
            },
            createUpload: { _, _, _, _, _, _ in
                throw PlatformError("unused", status: 500)
            },
            downloadLookup: { _ in nil }
        )
        runTask = Task { try await server.run() }
        try await server.waitUntilListening()
    }

    override func tearDown() async throws {
        if let server { await server.stop() }
        runTask?.cancel()
        if let root { try? FileManager.default.removeItem(at: root) }
        try await super.tearDown()
    }

    private func reservePort() throws -> (Int32, UInt16) {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        XCTAssertGreaterThanOrEqual(fd, 0)
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_addr.s_addr = INADDR_ANY
        addr.sin_port = 0
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        XCTAssertEqual(bound, 0)
        XCTAssertEqual(Darwin.listen(fd, 4), 0)
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        let got = withUnsafeMutablePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                getsockname(fd, $0, &len)
            }
        }
        XCTAssertEqual(got, 0)
        return (fd, UInt16(bigEndian: addr.sin_port))
    }

    private func unusedPort() throws -> UInt16 {
        let (fd, port) = try reservePort()
        Darwin.close(fd)
        return port
    }

    private func request(
        _ path: String,
        method: String = "GET",
        host: String = "127.0.0.1",
        headers: [String: String] = [:],
        body: Data = Data(),
        on port: UInt16
    ) throws -> WireResponse {
        let client = try TCPClient(host: host, port: port)
        var lines = ["\(method) \(path) HTTP/1.1", "Host: \(host):\(port)", "Connection: close"]
        for (k, v) in headers { lines.append("\(k): \(v)") }
        if !body.isEmpty { lines.append("Content-Length: \(body.count)") }
        try client.write(lines.joined(separator: "\r\n") + "\r\n\r\n")
        if !body.isEmpty { try client.write(body) }
        return try client.response()
    }

    func testShortTokenGenerationAndURLHelpers() {
        let alphabet = Set("0123456789ABCDEFGHJKMNPQRSTVWXYZ")
        for _ in 0..<64 {
            let tok = DirectNetworkConfig.generateToken()
            XCTAssertEqual(tok.count, 6)
            XCTAssertTrue(tok.allSatisfy { alphabet.contains($0) }, "invalid char in \(tok)")
            XCTAssertTrue(DirectNetworkConfig.isShortToken(tok))
        }

        XCTAssertEqual(
            DirectNetwork.shareURL(ip: "192.168.100.100", port: 7444, token: "A3K9M7"),
            "http://192.168.100.100:7444/t/A3K9M7"
        )
        XCTAssertEqual(
            DirectNetwork.qrURL(ip: "192.168.100.100", port: 7444, token: "A3K9M7"),
            "HTTP://192.168.100.100:7444/T/A3K9M7"
        )

        let legacy = "0123456789abcdef0123456789abcdef"
        XCTAssertFalse(DirectNetworkConfig.isShortToken(legacy))
        XCTAssertEqual(
            DirectNetwork.shareURL(ip: "192.168.1.42", port: 7444, token: legacy),
            "http://192.168.1.42:7444/?token=\(legacy)"
        )
        XCTAssertEqual(
            DirectNetwork.qrURL(ip: "192.168.1.42", port: 7444, token: legacy),
            "http://192.168.1.42:7444/?token=\(legacy)"
        )
    }

    func testCoreImageQRProducesVersion2ForShortLANURL() {
        let qrURL = DirectNetwork.qrURL(ip: "192.168.100.100", port: 7444, token: "A3K9M7")
        let filter = CIFilter.qrCodeGenerator()
        filter.message = Data(qrURL.utf8)
        filter.correctionLevel = "L"
        guard let output = filter.outputImage else {
            return XCTFail("CIFilter.qrCodeGenerator returned nil")
        }
        // CoreImage includes a 1-module quiet zone around the 25x25 Version 2 matrix -> 27x27.
        XCTAssertEqual(Int(output.extent.width), 27)
        XCTAssertEqual(Int(output.extent.height), 27)
    }

    func testShortPathBootstrapAndCrockfordNormalization() async throws {
        let directPort = try unusedPort()
        let token = "A0K1M7"
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: token))
        let directOrigin = "http://127.0.0.1:\(directPort)"

        // GET /T/<token> sets HttpOnly cookie and 302 redirects to /
        let upper = try request("/T/\(token)", on: directPort)
        XCTAssertEqual(upper.status, 302)
        XCTAssertEqual(upper.headers["location"], "/")
        XCTAssertEqual(upper.headers["referrer-policy"], "no-referrer")
        let upperCookie = upper.headers["set-cookie"] ?? ""
        XCTAssertTrue(upperCookie.contains("tr_direct=\(token)"))
        XCTAssertTrue(upperCookie.contains("Max-Age=31536000"))
        XCTAssertTrue(upperCookie.contains("HttpOnly"))

        // GET /t/<normalized> (lowercase + hyphen + o->0, l->1) sets canonical cookie and 302 redirects to /
        let lower = try request("/t/ao-klm7", on: directPort)
        XCTAssertEqual(lower.status, 302)
        XCTAssertEqual(lower.headers["location"], "/")
        XCTAssertTrue((lower.headers["set-cookie"] ?? "").contains("tr_direct=\(token)"))

        // POST /api/auth accepts normalized Crockford input (spaces, hyphen, o->0, i/l->1)
        for variant in ["a0k-1m7", " aok im7 ", "AOKLM7", "a0k1m7"] {
            let auth = try request(
                "/api/auth",
                method: "POST",
                headers: ["Origin": directOrigin],
                body: Data("{\"token\":\"\(variant)\"}".utf8),
                on: directPort
            )
            XCTAssertEqual(auth.status, 200, "variant \(variant) should authenticate")
            XCTAssertTrue((auth.headers["set-cookie"] ?? "").contains("tr_direct=\(token)"))
        }

        // Resulting cookie authenticates /api/state
        let state = try request("/api/state", headers: ["Cookie": "tr_direct=\(token)"], on: directPort)
        XCTAssertEqual(state.status, 200)
        XCTAssertEqual(state.json["direct"] as? Bool, true)
    }

    func testLegacyHexTokenRemainsExactAndCompatible() async throws {
        let directPort = try unusedPort()
        let legacy = "0123456789abcdef0123456789abcdef"
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: legacy))
        let directOrigin = "http://127.0.0.1:\(directPort)"

        let bootstrap = try request("/?token=\(legacy)", on: directPort)
        XCTAssertEqual(bootstrap.status, 200)
        XCTAssertTrue((bootstrap.headers["set-cookie"] ?? "").contains("tr_direct=\(legacy)"))

        // Legacy tokens must NOT be Crockford-normalized (uppercase/hyphenated should fail).
        let wrong = try request(
            "/api/auth",
            method: "POST",
            headers: ["Origin": directOrigin],
            body: Data("{\"token\":\"\(legacy.uppercased())\"}".utf8),
            on: directPort
        )
        XCTAssertEqual(wrong.status, 401)
    }

    func testRateLimitReturns429WithRetryAfterAndResetsOnRotationOrSuccess() async throws {
        let directPort = try unusedPort()
        let token = "A3K9M7"
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: token))
        let directOrigin = "http://127.0.0.1:\(directPort)"

        // 4 wrong attempts + 1 success clears failure state
        for _ in 0..<4 {
            let r = try request(
                "/api/auth",
                method: "POST",
                headers: ["Origin": directOrigin],
                body: Data("{\"token\":\"ZZZZZZ\"}".utf8),
                on: directPort
            )
            XCTAssertEqual(r.status, 401)
        }
        let ok = try request(
            "/api/auth",
            method: "POST",
            headers: ["Origin": directOrigin],
            body: Data("{\"token\":\"a3k-9m7\"}".utf8),
            on: directPort
        )
        XCTAssertEqual(ok.status, 200)

        // 5 consecutive wrong attempts across /api/auth and /T/ trigger 429 with Retry-After
        for i in 0..<5 {
            if i < 3 {
                let r = try request(
                    "/api/auth",
                    method: "POST",
                    headers: ["Origin": directOrigin],
                    body: Data("{\"token\":\"WRONG1\"}".utf8),
                    on: directPort
                )
                XCTAssertEqual(r.status, 401)
            } else {
                let r = try request("/T/WRONG2", on: directPort)
                XCTAssertEqual(r.status, 302)
                XCTAssertNil(r.headers["set-cookie"])
            }
        }

        let limitedAuth = try request(
            "/api/auth",
            method: "POST",
            headers: ["Origin": directOrigin],
            body: Data("{\"token\":\"\(token)\"}".utf8),
            on: directPort
        )
        XCTAssertEqual(limitedAuth.status, 429)
        let retryAfter = Int(limitedAuth.headers["retry-after"] ?? "") ?? 0
        XCTAssertTrue((1...60).contains(retryAfter), "expected Retry-After in 1...60, got \(retryAfter)")

        let limitedPath = try request("/T/\(token)", on: directPort)
        XCTAssertEqual(limitedPath.status, 429)
        XCTAssertNotNil(limitedPath.headers["retry-after"])

        // Token rotation clears rate-limit state immediately
        let rotated = "B4M8N2"
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: rotated))
        let afterRotate = try request("/T/\(rotated)", on: directPort)
        XCTAssertEqual(afterRotate.status, 302)
        XCTAssertTrue((afterRotate.headers["set-cookie"] ?? "").contains("tr_direct=\(rotated)"))
    }

    func testPerIPRateLimitIsolationAcrossDistinctClientIPs() async throws {
        guard let altIP = DirectNetwork.interfaces().first(where: { $0.address != "127.0.0.1" })?.address else {
            throw XCTSkip("No secondary IPv4 interface available to test distinct client IPs")
        }
        let directPort = try unusedPort()
        let token = "C5N7P3"
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: token))

        // 5 failures from 127.0.0.1 rate-limit 127.0.0.1 only.
        for _ in 0..<5 {
            let r = try request("/T/WRONG1", host: "127.0.0.1", on: directPort)
            XCTAssertEqual(r.status, 302)
            XCTAssertNil(r.headers["set-cookie"])
        }

        let limitedSelf = try request("/T/\(token)", host: "127.0.0.1", on: directPort)
        XCTAssertEqual(limitedSelf.status, 429)
        let retryAfter = Int(limitedSelf.headers["retry-after"] ?? "") ?? 0
        XCTAssertTrue((1...60).contains(retryAfter))

        // Offending IP is also blocked during cooldown even with the valid cookie.
        let limitedSelfCookie = try request("/api/state", host: "127.0.0.1", headers: ["Cookie": "tr_direct=\(token)"], on: directPort)
        XCTAssertEqual(limitedSelfCookie.status, 429)

        // Distinct client IP with a valid cookie or fresh login is unaffected.
        let okAltCookie = try request("/api/state", host: altIP, headers: ["Cookie": "tr_direct=\(token)"], on: directPort)
        XCTAssertEqual(okAltCookie.status, 200)
        let okAlt = try request("/T/\(token)", host: altIP, on: directPort)
        XCTAssertEqual(okAlt.status, 302)
        XCTAssertTrue((okAlt.headers["set-cookie"] ?? "").contains("tr_direct=\(token)"))
    }

    func testCookieGuessesTriggerRateLimitAndBlockEvenValidCookieDuringCooldown() async throws {
        let directPort = try unusedPort()
        let token = "D6P8R4"
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: token))

        // First 4 wrong cookie guesses return 401 and clear the stale cookie.
        for i in 1...4 {
            let r = try request("/api/status", headers: ["Cookie": "tr_direct=BAD00\(i)"], on: directPort)
            XCTAssertEqual(r.status, 401)
            let sc = r.headers["set-cookie"] ?? ""
            XCTAssertTrue(sc.contains("tr_direct=;"), "stale cookie should be cleared on 401, got: \(sc)")
            XCTAssertTrue(sc.contains("Max-Age=0"), "stale cookie clear should include Max-Age=0, got: \(sc)")
        }

        // 5th wrong cookie guess trips the threshold and returns 429 with Retry-After + cookie clear.
        let fifth = try request("/api/status", headers: ["Cookie": "tr_direct=BAD005"], on: directPort)
        XCTAssertEqual(fifth.status, 429)
        let retryFifth = Int(fifth.headers["retry-after"] ?? "") ?? 0
        XCTAssertTrue((1...60).contains(retryFifth))
        XCTAssertTrue((fifth.headers["set-cookie"] ?? "").contains("Max-Age=0"))

        // 6th request from the same IP carrying the valid cookie is also rejected with 429 during cooldown.
        let validDuringCooldown = try request("/api/status", headers: ["Cookie": "tr_direct=\(token)"], on: directPort)
        XCTAssertEqual(validDuringCooldown.status, 429)
        let retrySixth = Int(validDuringCooldown.headers["retry-after"] ?? "") ?? 0
        XCTAssertTrue((1...60).contains(retrySixth))

        // Unauthenticated GET / with NO cookie still loads the login page normally.
        let loginPage = try request("/", on: directPort)
        XCTAssertEqual(loginPage.status, 200)
    }

    func testSettingsStoreEnforcesAndRepairsPrivatePermissions() throws {
        let dir = root.appendingPathComponent("settings-acl", isDirectory: true)
        let file = dir.appendingPathComponent("settings.json")
        try SettingsStore.saveDirectNetwork(DirectNetworkConfig(enabled: true, port: 7444, token: "A3K9M7"), to: file)

        var dst = stat()
        var fst = stat()
        XCTAssertEqual(Darwin.lstat(dir.path, &dst), 0)
        XCTAssertEqual(dst.st_mode & 0o777, 0o700)
        XCTAssertEqual(Darwin.lstat(file.path, &fst), 0)
        XCTAssertEqual(fst.st_mode & 0o777, 0o600)

        // Loosen permissions and verify load repairs both dir and file modes.
        XCTAssertEqual(Darwin.chmod(dir.path, 0o755), 0)
        XCTAssertEqual(Darwin.chmod(file.path, 0o644), 0)
        let loaded = SettingsStore.loadDirectNetwork(from: file)
        XCTAssertEqual(loaded.token, "A3K9M7")
        XCTAssertEqual(Darwin.lstat(dir.path, &dst), 0)
        XCTAssertEqual(dst.st_mode & 0o777, 0o700)
        XCTAssertEqual(Darwin.lstat(file.path, &fst), 0)
        XCTAssertEqual(fst.st_mode & 0o777, 0o600)
    }

    func testExcludedIPv4FiltersBenchmarkProxyRange() {
        for ip in ["127.0.0.1", "169.254.10.20", "198.18.0.1", "198.18.0.2", "198.19.0.1", "198.19.255.254"] {
            XCTAssertTrue(DirectNetwork.isExcludedIPv4(ip), "expected \(ip) to be excluded")
        }
        for ip in ["198.17.255.254", "198.20.0.1", "198.180.1.1", "192.168.1.42", "10.0.0.5", "172.16.0.5", "100.64.0.1"] {
            XCTAssertFalse(DirectNetwork.isExcludedIPv4(ip), "expected \(ip) to be allowed")
        }
    }

    func testResolveHostIPSupportsActiveLinkLocalWithoutDefaultLeak() {
        let lan = DirectNetworkInterface(name: "en0", address: "192.168.1.20", label: "LAN · 192.168.1.20")
        let llPrimary = DirectNetworkInterface(name: "en5", address: "169.254.10.20", label: "en5 · 169.254.10.20")
        let llAlt = DirectNetworkInterface(name: "en6", address: "169.254.88.5", label: "en6 · 169.254.88.5")

        // Explicit local 169.254.x.x Host header matches active local link-local interface
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "169.254.10.20:7444", clientIP: "169.254.42.9", active: [lan], linkLocal: [llPrimary, llAlt]),
            "169.254.10.20"
        )
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "[::ffff:169.254.10.20]:7444", clientIP: "::ffff:169.254.42.9", active: [lan], linkLocal: [llPrimary, llAlt]),
            "169.254.10.20"
        )
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "169.254.88.5:7444", clientIP: "169.254.42.9", active: [lan], linkLocal: [llPrimary, llAlt]),
            "169.254.88.5"
        )
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "169.254.10.20:7444", clientIP: "169.254.42.9", active: [], linkLocal: [llPrimary, llAlt]),
            "169.254.10.20"
        )

        // Link-local peer with non-IP Host header resolves to local link-local interface (/24 preferred, then /16)
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "mac.local:7444", clientIP: "169.254.88.99", active: [lan], linkLocal: [llPrimary, llAlt]),
            "169.254.88.5"
        )
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "mac.local:7444", clientIP: "::ffff:169.254.88.99", active: [lan], linkLocal: [llPrimary, llAlt]),
            "169.254.88.5"
        )
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "mac.local:7444", clientIP: "169.254.42.9", active: [lan], linkLocal: [llPrimary, llAlt]),
            "169.254.10.20"
        )
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "mac.local:7444", clientIP: "169.254.42.9", active: [], linkLocal: [llPrimary, llAlt]),
            "169.254.10.20"
        )

        // Spoofed/non-local 169.254.x.x Host header is rejected
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "169.254.99.99:7444", clientIP: "192.168.1.55", active: [lan], linkLocal: [llPrimary, llAlt]),
            "192.168.1.20"
        )
        XCTAssertNil(
            DirectNetwork.resolveHostIP(hostHeader: "169.254.99.99:7444", clientIP: "192.168.1.55", active: [], linkLocal: [llPrimary, llAlt])
        )
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "169.254.10.20:7444", clientIP: "192.168.1.55", active: [lan], linkLocal: []),
            "192.168.1.20"
        )

        // Normal non-link-local requests never fall back to link-local interfaces
        XCTAssertEqual(
            DirectNetwork.resolveHostIP(hostHeader: "192.168.1.20:7444", clientIP: "192.168.1.55", active: [lan], linkLocal: [llPrimary, llAlt]),
            "192.168.1.20"
        )
        XCTAssertNil(
            DirectNetwork.resolveHostIP(hostHeader: "mac.local:7444", clientIP: "192.168.1.55", active: [], linkLocal: [llPrimary, llAlt])
        )
    }

    func testOccupiedPortRecoveryAllowsPortChangeWhileDisabled() async throws {
        // Hold an occupied port on INADDR_ANY so enabling Direct Network on it fails.
        let (fd, occupiedPort) = try reservePort()
        defer { Darwin.close(fd) }

        let token = "K4M9N2"
        do {
            try await server.configureDirect(DirectNetworkConfig(enabled: true, port: occupiedPort, token: token))
            XCTFail("expected occupied port to fail")
        } catch {
            // Expected bind failure
        }

        // Changing port while still disabled succeeds without binding.
        let freePort = try unusedPort()
        try await server.configureDirect(DirectNetworkConfig(enabled: false, port: freePort, token: token))

        // Enabling on the newly saved port succeeds.
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: freePort, token: token))
        let res = try request("/", on: freePort)
        XCTAssertEqual(res.status, 200)
    }

    func testFirstRunDirectNetworkDefaultDependsOnTailscaleInstallation() throws {
        let dir = root.appendingPathComponent("first-run-default", isDirectory: true)
        let file = dir.appendingPathComponent("settings.json")

        let unsetNoTS = SettingsStore.loadDirectNetwork(from: file, tailscaleInstalled: { false })
        XCTAssertTrue(unsetNoTS.enabled)
        XCTAssertEqual(unsetNoTS.port, DirectNetworkConfig.defaultPort)

        let unsetWithTS = SettingsStore.loadDirectNetwork(from: file, tailscaleInstalled: { true })
        XCTAssertFalse(unsetWithTS.enabled)
        XCTAssertEqual(unsetWithTS.port, DirectNetworkConfig.defaultPort)

        try SettingsStore.saveDirectNetwork(DirectNetworkConfig(enabled: false, port: 7444, token: "A3K9M7"), to: file)
        let explicitFalseNoTS = SettingsStore.loadDirectNetwork(from: file, tailscaleInstalled: { false })
        XCTAssertFalse(explicitFalseNoTS.enabled)
        XCTAssertEqual(explicitFalseNoTS.token, "A3K9M7")

        try Data("{\"directNetwork\":{\"enabled\":false}}".utf8).write(to: file)
        let partialFalseNoTS = SettingsStore.loadDirectNetwork(from: file, tailscaleInstalled: { false })
        XCTAssertFalse(partialFalseNoTS.enabled)
        XCTAssertEqual(partialFalseNoTS.port, DirectNetworkConfig.defaultPort)

        try SettingsStore.saveDirectNetwork(DirectNetworkConfig(enabled: true, port: 8444, token: "B4M7N9"), to: file)
        let explicitTrueWithTS = SettingsStore.loadDirectNetwork(from: file, tailscaleInstalled: { true })
        XCTAssertTrue(explicitTrueWithTS.enabled)
        XCTAssertEqual(explicitTrueWithTS.port, 8444)

        let missingBin = dir.appendingPathComponent("missing-tailscale").path
        XCTAssertFalse(TSAccess.isInstalled(candidates: [missingBin]))

        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let fakeBin = dir.appendingPathComponent("tailscale")
        try Data("#!/bin/sh\nexit 0\n".utf8).write(to: fakeBin)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: fakeBin.path)
        XCTAssertTrue(TSAccess.isInstalled(candidates: [missingBin, fakeBin.path]))
    }
}
