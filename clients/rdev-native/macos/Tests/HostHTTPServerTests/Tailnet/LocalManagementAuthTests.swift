import Darwin
import Foundation
import XCTest
@testable import TailRemote

final class LocalManagementAuthTests: XCTestCase {
    private var root: URL!

    override func setUp() async throws {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("TailRemote-local-auth-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    }

    override func tearDown() async throws {
        if let root {
            try? FileManager.default.removeItem(at: root)
        }
    }

    private func send(
        port: UInt16,
        path: String,
        method: String = "GET",
        headers: [String: String] = [:],
        body: Data = Data()
    ) throws -> WireResponse {
        let client = try TCPClient(port: port)
        var fields = headers
        if !fields.keys.contains(where: { $0.lowercased() == "host" }) {
            fields["Host"] = "127.0.0.1:\(port)"
        }
        if !fields.keys.contains(where: { $0.lowercased() == "content-length" }) {
            fields["Content-Length"] = String(body.count)
        }
        let head = "\(method) \(path) HTTP/1.1\r\n"
            + fields.map { "\($0.key): \($0.value)\r\n" }.joined()
            + "\r\n"
        try client.write(head)
        if !body.isEmpty { try client.write(body) }
        return try client.response(head: method == "HEAD")
    }

    func testLoopbackManagementRequiresValidLocalKeyHeader() async throws {
        let webRoot = root.appendingPathComponent("Web")
        try FileManager.default.createDirectory(at: webRoot, withIntermediateDirectories: true)
        try Data("<!doctype html><title>local</title>".utf8).write(to: webRoot.appendingPathComponent("index.html"))
        let keyURL = root.appendingPathComponent("cfg/local.key")

        let server = HostHTTPServer(
            webRoot: webRoot,
            port: 0,
            handler: { req in
                try .json(["path": req.path, "local": req.local])
            },
            createUpload: { _, _, _, _, _, _ in throw SocketFailure("unused") },
            downloadLookup: { _ in nil },
            localKeyURL: keyURL
        )
        let runTask = Task { try await server.run() }
        defer { runTask.cancel() }

        try await server.waitUntilListening()
        let boundPort = await server.listeningPort
        let port = try XCTUnwrap(boundPort)
        let origin = "http://127.0.0.1:\(port)"

        let persisted = try XCTUnwrap(LocalKeyStore.read(from: keyURL))
        XCTAssertEqual(persisted, server.localKey)
        XCTAssertTrue(LocalKeyStore.isValidKey(persisted))

        // Missing header -> 403 on all loopback routes.
        XCTAssertEqual(try send(port: port, path: "/").status, 403)
        XCTAssertEqual(try send(port: port, path: "/api/status").status, 403)
        XCTAssertEqual(
            try send(port: port, path: "/api/direct", method: "POST", headers: ["Origin": origin], body: Data("{}".utf8)).status,
            403
        )
        XCTAssertEqual(
            try send(port: port, path: "/api/update/check", method: "POST", headers: ["Origin": origin], body: Data("{}".utf8)).status,
            403
        )

        // Wrong header -> 403.
        let wrongKey = String(repeating: "0", count: LocalKeyStore.keyHexLength)
        XCTAssertEqual(
            try send(port: port, path: "/api/status", headers: [LocalKeyStore.headerName: wrongKey]).status,
            403
        )
        XCTAssertEqual(
            try send(
                port: port,
                path: "/api/direct",
                method: "POST",
                headers: ["Origin": origin, LocalKeyStore.headerName: wrongKey],
                body: Data("{}".utf8)
            ).status,
            403
        )

        // Valid header -> 200 with local == true; Origin check still enforced.
        let okStatus = try send(port: port, path: "/api/status", headers: [LocalKeyStore.headerName: persisted])
        XCTAssertEqual(okStatus.status, 200)
        XCTAssertEqual(okStatus.json["local"] as? Bool, true)

        XCTAssertEqual(
            try send(
                port: port,
                path: "/api/direct",
                method: "POST",
                headers: [LocalKeyStore.headerName: persisted],
                body: Data("{}".utf8)
            ).status,
            403
        )
        let okDirect = try send(
            port: port,
            path: "/api/direct",
            method: "POST",
            headers: ["Origin": origin, LocalKeyStore.headerName: persisted],
            body: Data("{}".utf8)
        )
        XCTAssertEqual(okDirect.status, 200)
        XCTAssertEqual(okDirect.json["local"] as? Bool, true)

        await server.stop()
        _ = await runTask.result
        XCTAssertFalse(FileManager.default.fileExists(atPath: keyURL.path))
    }

    func testLocalKeyStorePermissionsSymlinkRejectionAndSafeRemoval() throws {
        let dir = root.appendingPathComponent("secure")
        let keyURL = dir.appendingPathComponent("local.key")
        let firstKey = LocalKeyStore.generateKey()
        let secondKey = LocalKeyStore.generateKey()
        XCTAssertNotEqual(firstKey, secondKey)

        try LocalKeyStore.write(firstKey, to: keyURL)
        var st = stat()
        XCTAssertEqual(Darwin.lstat(keyURL.path, &st), 0)
        XCTAssertEqual(st.st_mode & 0o777, 0o600)
        XCTAssertEqual(LocalKeyStore.read(from: keyURL), firstKey)

        // Atomic replacement overwrites stale key.
        try LocalKeyStore.write(secondKey, to: keyURL)
        XCTAssertEqual(LocalKeyStore.read(from: keyURL), secondKey)

        // Removal with non-matching key preserves current key.
        LocalKeyStore.remove(at: keyURL, matching: firstKey)
        XCTAssertEqual(LocalKeyStore.read(from: keyURL), secondKey)

        // Group/world-readable key file is rejected by reader.
        XCTAssertEqual(Darwin.chmod(keyURL.path, 0o644), 0)
        XCTAssertNil(LocalKeyStore.read(from: keyURL))
        XCTAssertEqual(Darwin.chmod(keyURL.path, 0o600), 0)
        XCTAssertEqual(LocalKeyStore.read(from: keyURL), secondKey)

        // Symlinked key file is rejected by reader.
        let target = root.appendingPathComponent("outside.key")
        try Data((secondKey + "\n").utf8).write(to: target)
        let linkURL = dir.appendingPathComponent("link.key")
        try FileManager.default.createSymbolicLink(at: linkURL, withDestinationURL: target)
        XCTAssertNil(LocalKeyStore.read(from: linkURL))

        LocalKeyStore.remove(at: keyURL, matching: secondKey)
        XCTAssertFalse(FileManager.default.fileExists(atPath: keyURL.path))

        var lockStat = stat()
        XCTAssertEqual(Darwin.lstat(keyURL.path + ".lock", &lockStat), 0)
        XCTAssertEqual(lockStat.st_mode & 0o777, 0o600)
    }
}
