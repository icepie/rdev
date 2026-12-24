import CryptoKit
import Darwin
import Foundation
import XCTest
@testable import TailRemote

func digest(_ data: Data) -> String {
    SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
}

func payload(_ size: Int) -> Data {
    let pattern = (0..<65536).map { UInt8(truncatingIfNeeded: $0 &* 31 &+ $0 / 251) }
    var data = Data(capacity: size)
    while data.count < size { data.append(contentsOf: pattern.prefix(min(pattern.count, size - data.count))) }
    return data
}

final class HostHTTPServerTests: XCTestCase {
    var root: URL!
    var uploads: URL!
    private var server: HostHTTPServer!
    private var task: Task<Void, Error>!
    private var port: UInt16 = 0
    private let secret = "contract-test-passcode"
    private var authority: String { "127.0.0.1:\(port)" }
    var origin: String { "http://\(authority)" }
    private let index = Data("<!doctype html><title>HTTP contract fixture</title>".utf8)

    override func setUp() async throws {
        root = FileManager.default.temporaryDirectory.appendingPathComponent("TailRemote-contract-\(UUID())")
        uploads = root.appendingPathComponent("uploads")
        try FileManager.default.createDirectory(at: uploads, withIntermediateDirectories: true)
        let webRoot = root.appendingPathComponent("Web")
        try FileManager.default.createDirectory(at: webRoot, withIntermediateDirectories: true)
        try Data("private parent resource".utf8).write(to: root.appendingPathComponent("Info.plist"))
        try index.write(to: webRoot.appendingPathComponent("index.html"))
        for file in ["app.js", "style.css", "image.webp", "icon.png", "icon.svg", "app.webmanifest"] {
            try Data("fixture:\(file)".utf8).write(to: webRoot.appendingPathComponent(file))
        }
        let directory = uploads!
        let download = root.appendingPathComponent("download.bin")
        let transfer = await MainActor.run { PlatformTransfer() }
        server = HostHTTPServer(webRoot: webRoot, port: 0, handler: { request in
            try .json([
                "method": request.method, "path": request.path, "size": request.body.count,
                "sha256": digest(request.body), "local": request.local, "direct": request.direct,
                "clientIP": request.clientIP ?? "", "host": request.hostHeader ?? "",
                "token": request.directToken ?? ""
            ])
        }, createUpload: { name, destination, relPath, transferId, isDirectory, destinationPath in
            try await HTTPFileIO.run {
                try transfer.createUploadFileWithLease(
                    filename: name,
                    destination: destination,
                    relativePath: relPath,
                    transferId: transferId,
                    isDirectory: isDirectory,
                    destinationPath: destinationPath,
                    baseDirectoryOverride: destination == "folder" ? nil : directory
                )
            }
        }, downloadLookup: { token in
            token == "known" ? (download, "文件 café.png") : nil
        }, tailscaleProxyVerifier: { _, _, _ in true })
        let instance = server!
        task = Task { try await instance.run() }
        try await instance.waitUntilListening()
        let boundPort = await instance.listeningPort
        port = try XCTUnwrap(boundPort)
    }

    override func tearDown() async throws {
        await server?.stop()
        task?.cancel()
        _ = await task?.result
        if let root { try FileManager.default.removeItem(at: root) }
    }

    func request(_ path: String = "/", method: String = "GET", headers: [String: String] = [:],
                 body: Data = Data(), on targetPort: UInt16? = nil) throws -> WireResponse {
        let client = try TCPClient(port: targetPort ?? port)
        var fields = headers
        if !fields.keys.contains(where: { $0.lowercased() == "host" }) {
            fields["Host"] = "127.0.0.1:\(targetPort ?? port)"
        }
        if !fields.keys.contains(where: { $0.lowercased() == "x-forwarded-for" || $0.lowercased() == "x-tailremote-local" }),
           fields.first(where: { $0.key.lowercased() == "host" })?.value == "127.0.0.1:\(targetPort ?? port)" {
            fields[LocalKeyStore.headerName] = server.localKey
        }
        if !fields.keys.contains(where: { $0.lowercased() == "content-length" }) {
            fields["Content-Length"] = String(body.count)
        }
        try client.write("\(method) \(path) HTTP/1.1\r\n" + fields.map { "\($0.key): \($0.value)\r\n" }.joined() + "\r\n")
        try client.write(body)
        return try client.response(head: method == "HEAD")
    }

    private func direct(_ newPort: UInt16) async throws {
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: newPort, token: secret))
    }

    /// Reserve an OS-assigned free port. Held listeners also exercise bind failure.
    private func reservePort() throws -> (Int32, UInt16) {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        var address = sockaddr_in()
        address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        address.sin_family = sa_family_t(AF_INET)
        address.sin_addr.s_addr = inet_addr("0.0.0.0")
        let result = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard result == 0, listen(fd, 16) == 0 else { Darwin.close(fd); throw SocketFailure("reserve port") }
        var length = socklen_t(MemoryLayout<sockaddr_in>.size)
        _ = withUnsafeMutablePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &length) }
        }
        return (fd, UInt16(bigEndian: address.sin_port))
    }

    private func unusedPort() throws -> UInt16 {
        let (fd, port) = try reservePort()
        Darwin.close(fd)
        return port
    }

    func withServer(
        downloadLookup: @escaping @Sendable (String) -> (URL, String)? = { _ in nil },
        appleTouchIconProvider: (@Sendable () -> Data?)? = nil,
        pacer: HTTPTransferPacer = HTTPTransferPacer(),
        body: (HostHTTPServer, UInt16) async throws -> Void
    ) async throws {
        let directory = uploads!
        let transfer = await MainActor.run { PlatformTransfer() }
        let instance = HostHTTPServer(
            webRoot: root.appendingPathComponent("Web"),
            port: 0,
            handler: { _ in try .json(["ok": true]) },
            createUpload: { name, destination, relPath, transferId, isDirectory, destinationPath in
                try await HTTPFileIO.run {
                    try transfer.createUploadFileWithLease(
                        filename: name,
                        destination: destination,
                        relativePath: relPath,
                        transferId: transferId,
                        isDirectory: isDirectory,
                        destinationPath: destinationPath,
                        baseDirectoryOverride: destination == "folder" ? nil : directory
                    )
                }
            },
            downloadLookup: downloadLookup,
            appleTouchIconProvider: appleTouchIconProvider,
            pacer: pacer,
            localKey: server.localKey
        )
        let serverTask = Task { try await instance.run() }
        do {
            try await instance.waitUntilListening()
            let boundPort = await instance.listeningPort
            let serverPort = try XCTUnwrap(boundPort)
            try await body(instance, serverPort)
        } catch {
            await instance.stop()
            serverTask.cancel()
            _ = await serverTask.result
            throw error
        }
        await instance.stop()
        serverTask.cancel()
        _ = await serverTask.result
    }

    func testFragmentedHeadersAndSequentialKeepAlive() throws {
        let client = try TCPClient(port: port)
        let localHdr = "\(LocalKeyStore.headerName): \(server.localKey)\r\n"
        let bytes = Array("GET / HTTP/1.1\r\nhost: \(authority)\r\n\(localHdr)\r\n".utf8)
        var offset = 0
        while offset < bytes.count {
            let size = min(offset % 3 + 1, bytes.count - offset)
            try client.write(Data(bytes[offset..<offset + size]))
            offset += size
            usleep(1000)
        }
        let first = try client.response()
        XCTAssertEqual(first.status, 200)
        XCTAssertEqual(first.body, index)
        let body = Data("{\"hello\":\"keep alive\"}".utf8)
        try client.write("POST /api/offer HTTP/1.1\r\nhost: \(authority)\r\norigin: \(origin)\r\n\(localHdr)content-length: \(body.count)\r\n\r\n")
        try client.write(body)
        let second = try client.response()
        XCTAssertEqual(second.status, 200)
        XCTAssertEqual(second.json["sha256"] as? String, digest(body))
        try client.write("HEAD /style.css HTTP/1.1\r\nHost: \(authority)\r\n\(localHdr)\r\n")
        let third = try client.response(head: true)
        XCTAssertEqual(third.status, 200)
        XCTAssertTrue(third.body.isEmpty)
        // Another response proves HEAD left no payload bytes in the stream.
        try client.write("GET /app.js HTTP/1.1\r\nHost: \(authority)\r\n\(localHdr)\r\n")
        XCTAssertEqual(try client.response().body, Data("fixture:app.js".utf8))
    }

    func testExpectContinueCurlStyleUpload() throws {
        let client = try TCPClient(port: port)
        let body = payload(64 * 1024)
        try client.write("POST /api/files/upload HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\nX-Filename: expect.bin\r\nContent-Length: \(body.count)\r\nExpect: 100-continue\r\n\r\n")
        XCTAssertTrue(client.readable(milliseconds: 500), "server must send Continue before the client sends its body")
        XCTAssertEqual(try client.response().status, 100)
        try client.write(body)
        let response = try client.response()
        XCTAssertEqual(response.status, 200)
        XCTAssertEqual(response.json["size"] as? Int, body.count)
        XCTAssertEqual(digest(try Data(contentsOf: uploads.appendingPathComponent("expect.bin"))), digest(body))
    }

    func testChunkedSingleMultipleAndEmptyUploads() throws {
        for chunks in [[Data("hello".utf8)], [Data("one".utf8), Data("two".utf8), Data("three".utf8)], []] {
            let client = try TCPClient(port: port)
            let name = "chunk-\(chunks.count).bin"
            try client.write("POST /api/files/upload HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\nX-Filename: \(name)\r\nTransfer-Encoding: chunked\r\n\r\n")
            for chunk in chunks {
                try client.write("\(String(chunk.count, radix: 16))\r\n")
                try client.write(chunk)
                try client.write("\r\n")
            }
            try client.write("0\r\n\r\n")
            let response = try client.response()
            let expected = chunks.reduce(into: Data()) { $0.append($1) }
            XCTAssertEqual(response.status, 200)
            XCTAssertEqual(response.json["size"] as? Int, expected.count)
            XCTAssertEqual(try Data(contentsOf: uploads.appendingPathComponent(name)), expected)
        }
    }

    func testMalformedChunkRemovesPartialFileAndServerStaysHealthy() throws {
        let client = try TCPClient(port: port)
        try client.write("POST /api/files/upload HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\nX-Filename: malformed.bin\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\ninvalid\r\n")
        let response = try client.response()
        XCTAssertEqual(response.status, 400)
        XCTAssertNotNil(response.json["error"])
        XCTAssertFalse(FileManager.default.fileExists(atPath: uploads.appendingPathComponent("malformed.bin").path))
        XCTAssertEqual(try request().status, 200)
    }

    func testLowercaseUploadHeadersPreserveFilenameAndBody() throws {
        let body = Data("lowercase headers".utf8)
        let response = try request("/api/files/upload", method: "POST", headers: [
            "host": authority, "origin": origin, "content-length": String(body.count),
            "x-filename": "lowercase.bin", "x-destination": "Downloads"
        ], body: body)
        XCTAssertEqual(response.status, 200)
        XCTAssertEqual(response.json["name"] as? String, "lowercase.bin")
        XCTAssertEqual(response.json["destination"] as? String, "downloads")
        XCTAssertEqual(response.json["size"] as? Int, body.count)
        XCTAssertEqual(try Data(contentsOf: uploads.appendingPathComponent("lowercase.bin")), body)
    }

    func testLargeContentLengthStreamingUpload() async throws {
        let body = payload(8 * 1024 * 1024 + 73)
        let source = root.appendingPathComponent("source.bin")
        try body.write(to: source)
        var upload = URLRequest(url: URL(string: "\(origin)/api/files/upload")!)
        upload.httpMethod = "POST"
        upload.setValue(origin, forHTTPHeaderField: "Origin")
        upload.setValue(server.localKey, forHTTPHeaderField: LocalKeyStore.headerName)
        upload.setValue("large.bin", forHTTPHeaderField: "x-filename")
        let dlConfig = URLSessionConfiguration.ephemeral
        dlConfig.httpAdditionalHeaders = [LocalKeyStore.headerName: server.localKey]
        let session = URLSession(configuration: dlConfig)
        defer { session.invalidateAndCancel() }
        let (data, response) = try await session.upload(for: upload, fromFile: source)
        XCTAssertEqual((response as? HTTPURLResponse)?.statusCode, 200)
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        XCTAssertEqual(json["size"] as? Int, body.count)
        XCTAssertEqual(digest(try Data(contentsOf: uploads.appendingPathComponent("large.bin"))), digest(body))
    }

    func testLargeChunkedStreamingUpload() throws {
        let body = payload(8 * 1024 * 1024 + 37)
        let client = try TCPClient(port: port)
        try client.write("POST /api/files/upload HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\nX-Filename: large-chunked.bin\r\nTransfer-Encoding: chunked\r\n\r\n")
        for start in stride(from: 0, to: body.count, by: 65536) {
            let chunk = body.subdata(in: start..<min(start + 65536, body.count))
            try client.write("\(String(chunk.count, radix: 16))\r\n")
            try client.write(chunk)
            try client.write("\r\n")
        }
        try client.write("0\r\n\r\n")
        let response = try client.response()
        XCTAssertEqual(response.status, 200)
        XCTAssertEqual(response.json["size"] as? Int, body.count)
        XCTAssertEqual(digest(try Data(contentsOf: uploads.appendingPathComponent("large-chunked.bin"))), digest(body))
    }

    func testDisconnectDuringUploadCleansPartialFiles() async throws {
        for reset in [false, true] {
            let client = try TCPClient(port: port)
            let name = "interrupted-\(reset).bin"
            let file = uploads.appendingPathComponent(name)
            try client.write("POST /api/files/upload HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\nX-Filename: \(name)\r\nContent-Length: 8388608\r\n\r\n")
            try client.write(payload(64 * 1024))
            for _ in 0..<100 {
                let attributes = try? FileManager.default.attributesOfItem(atPath: file.path)
                if (attributes?[.size] as? Int ?? 0) > 0 { break }
                try await Task.sleep(for: .milliseconds(10))
            }
            let attributes = try FileManager.default.attributesOfItem(atPath: file.path)
            XCTAssertGreaterThan(attributes[.size] as? Int ?? 0, 0, "upload must write bytes before disconnect")
            client.close(reset: reset)
            for _ in 0..<100 {
                if !FileManager.default.fileExists(atPath: file.path) { break }
                try await Task.sleep(for: .milliseconds(10))
            }
            XCTAssertFalse(FileManager.default.fileExists(atPath: file.path))
            XCTAssertEqual(try request().status, 200)
        }
    }

    func testLargeDownloadDigestUTF8DispositionAndUnknownToken() async throws {
        let body = payload(8 * 1024 * 1024 + 97)
        try body.write(to: root.appendingPathComponent("download.bin"))
        let dlConfig = URLSessionConfiguration.ephemeral
        dlConfig.httpAdditionalHeaders = [LocalKeyStore.headerName: server.localKey]
        let session = URLSession(configuration: dlConfig)
        defer { session.invalidateAndCancel() }
        let (file, response) = try await session.download(from: URL(string: "\(origin)/api/files/download?token=known")!)
        defer { try? FileManager.default.removeItem(at: file) }
        let http = try XCTUnwrap(response as? HTTPURLResponse)
        XCTAssertEqual(http.statusCode, 200)
        XCTAssertEqual(http.value(forHTTPHeaderField: "Content-Type"), "application/octet-stream")
        let disposition = try XCTUnwrap(http.value(forHTTPHeaderField: "Content-Disposition"))
        XCTAssertTrue(disposition.contains("attachment; filename=\"__ caf_.png\""))
        XCTAssertTrue(disposition.contains("filename*=UTF-8''%E6%96%87%E4%BB%B6%20caf%C3%A9.png"))
        XCTAssertEqual(digest(try Data(contentsOf: file)), digest(body))
        XCTAssertEqual(try request("/api/files/download?token=unknown").status, 404)
        XCTAssertEqual(try request("/api/files/download").status, 404)
    }

    func testDownloadRejectsFIFOWithoutWaitingForWriter() throws {
        let path = root.appendingPathComponent("download.bin").path
        XCTAssertEqual(mkfifo(path, 0o600), 0)
        let client = try TCPClient(port: port)
        try client.write("GET /api/files/download?token=known HTTP/1.1\r\nHost: \(authority)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\n\r\n")
        if !client.readable(milliseconds: 2000) {
            XCTFail("Download waited for a FIFO writer")
            // Release a blocked reader so teardown can stop the server on failure.
            let writer = Darwin.open(path, O_RDWR | O_NONBLOCK)
            defer { if writer >= 0 { Darwin.close(writer) } }
            _ = try client.response()
            return
        }
        XCTAssertEqual(try client.response().status, 404)
    }

    func testLoopbackHostOriginAndFunnelSecurity() async throws {
        await server.setRemoteURL(URL(string: "https://host.tailnet.test:7443"))
        XCTAssertEqual(try request(headers: ["Tailscale-Funnel-Request": "true"]).status, 403)
        XCTAssertEqual(try request(headers: ["Host": "unknown.test"]).status, 403)
        XCTAssertEqual(try request(headers: ["Host": "unknown.test", "X-Forwarded-For": "100.64.0.9"]).status, 403)
        XCTAssertEqual(try request(headers: ["Host": "host.tailnet.test:7443"]).status, 403)
        let accepted = try request("/api/state", headers: ["host": "host.tailnet.test:7443", "x-forwarded-for": "100.64.0.9"])
        XCTAssertEqual(accepted.status, 200)
        XCTAssertEqual(accepted.json["clientIP"] as? String, "100.64.0.9")
        XCTAssertEqual(accepted.json["local"] as? Bool, false)
        XCTAssertEqual(try request("/api/offer", method: "POST", headers: [
            "Host": "host.tailnet.test:7443", "X-Forwarded-For": "100.64.0.9",
            "Origin": "https://host.tailnet.test:7443"
        ]).status, 200)
        XCTAssertEqual(try request("/api/offer", method: "POST", headers: [
            "Host": "host.tailnet.test:7443", "X-Forwarded-For": "100.64.0.9"
        ]).status, 403)
        for badOrigin in [[:], ["Origin": "http://attacker.test"]] {
            XCTAssertEqual(try request("/api/offer", method: "POST", headers: badOrigin).status, 403)
            XCTAssertEqual(try request("/api/files/upload", method: "POST", headers: badOrigin).status, 403)
        }
        XCTAssertEqual(try request("/api/offer", method: "POST", headers: ["origin": origin.uppercased()]).status, 200)
        let client = try TCPClient(port: port)
        try client.write("GET / HTTP/1.1\r\n\r\n")
        XCTAssertEqual(try client.response().status, 403)
    }

    func testLoopbackTailscaleProxyPeerVerificationRejectsLocalProcessAndAcceptsVerifiedProxy() async throws {
        let webRoot = root.appendingPathComponent("Web")
        let strictServer = HostHTTPServer(
            webRoot: webRoot, port: 0,
            handler: { try .json(["path": $0.path, "local": $0.local, "clientIP": $0.clientIP ?? ""]) },
            createUpload: { _, _, _, _, _, _ in throw SocketFailure("unused") },
            downloadLookup: { _ in nil }
        )
        let strictTask = Task { try await strictServer.run() }
        defer { strictTask.cancel() }
        try await strictServer.waitUntilListening()
        let strictBoundPort = await strictServer.listeningPort
        let strictPort = try XCTUnwrap(strictBoundPort)
        await strictServer.setRemoteURL(URL(string: "https://host.tailnet.test:7443"))

        let forgedGet = try request("/api/state", headers: [
            "Host": "host.tailnet.test:7443",
            "X-Forwarded-For": "100.64.0.9"
        ], on: strictPort)
        XCTAssertEqual(forgedGet.status, 403)

        let forgedPost = try request("/api/offer", method: "POST", headers: [
            "Host": "host.tailnet.test:7443",
            "X-Forwarded-For": "100.64.0.9",
            "Origin": "https://host.tailnet.test:7443"
        ], on: strictPort)
        XCTAssertEqual(forgedPost.status, 403)

        let directLocal = try request("/api/state", headers: [LocalKeyStore.headerName: strictServer.localKey], on: strictPort)
        XCTAssertEqual(directLocal.status, 200)
        XCTAssertEqual(directLocal.json["local"] as? Bool, true)

        await strictServer.stop()
        _ = await strictTask.result

        let lock = NSLock()
        var observed: (String, UInt16, UInt16)?
        let verifiedServer = HostHTTPServer(
            webRoot: webRoot, port: 0,
            handler: { try .json(["path": $0.path, "local": $0.local, "clientIP": $0.clientIP ?? ""]) },
            createUpload: { _, _, _, _, _, _ in throw SocketFailure("unused") },
            downloadLookup: { _ in nil },
            tailscaleProxyVerifier: { clientIP, clientPort, serverPort in
                lock.lock(); observed = (clientIP, clientPort, serverPort); lock.unlock()
                return true
            }
        )
        let verifiedTask = Task { try await verifiedServer.run() }
        defer { verifiedTask.cancel() }
        try await verifiedServer.waitUntilListening()
        let verifiedBoundPort = await verifiedServer.listeningPort
        let verifiedPort = try XCTUnwrap(verifiedBoundPort)
        await verifiedServer.setRemoteURL(URL(string: "https://host.tailnet.test:7443"))

        let ok = try request("/api/state", headers: [
            "Host": "host.tailnet.test:7443",
            "X-Forwarded-For": "100.64.0.9"
        ], on: verifiedPort)
        XCTAssertEqual(ok.status, 200)
        XCTAssertEqual(ok.json["local"] as? Bool, false)
        XCTAssertEqual(ok.json["clientIP"] as? String, "100.64.0.9")

        lock.lock()
        let captured = observed
        lock.unlock()
        XCTAssertEqual(captured?.0, "127.0.0.1")
        XCTAssertGreaterThan(captured?.1 ?? 0, 0)
        XCTAssertEqual(captured?.2, verifiedPort)

        await verifiedServer.stop()
        _ = await verifiedTask.result
    }

    func testDirectCookieBootstrapAuthenticationAndSpoofedForwarding() async throws {
        let directPort = try unusedPort()
        try await direct(directPort)
        let bootstrap = try request("/?token=\(secret)&other=value", on: directPort)
        XCTAssertEqual(bootstrap.status, 200)
        XCTAssertEqual(bootstrap.headers["referrer-policy"], "no-referrer")
        XCTAssertEqual(bootstrap.headers["cache-control"], "no-store")
        let cookie = try XCTUnwrap(bootstrap.headers["set-cookie"])
        XCTAssertTrue(cookie.contains("tr_direct=\(secret)"))
        XCTAssertTrue(cookie.contains("HttpOnly"))
        XCTAssertTrue(cookie.contains("SameSite=Lax"))
        let denied = try request("/api/state", on: directPort)
        XCTAssertEqual(denied.status, 401)
        XCTAssertEqual(denied.json["authRequired"] as? Bool, true)
        let authenticated = try request("/api/state", headers: ["cookie": "other=a; tr_direct=\(secret)", "x-forwarded-for": "203.0.113.5"], on: directPort)
        XCTAssertEqual(authenticated.status, 200)
        XCTAssertEqual(authenticated.json["direct"] as? Bool, true)
        XCTAssertEqual(authenticated.json["local"] as? Bool, false)
        XCTAssertEqual(authenticated.json["clientIP"] as? String, "127.0.0.1")
        XCTAssertEqual(authenticated.json["token"] as? String, secret)
        XCTAssertEqual(try request(headers: ["Tailscale-Funnel-Request": "true"], on: directPort).status, 403)
        let directOrigin = "http://127.0.0.1:\(directPort)"
        for headers in [["Cookie": "tr_direct=\(secret)"], ["Cookie": "tr_direct=\(secret)", "Origin": "http://wrong.test"]] {
            XCTAssertEqual(try request("/api/offer", method: "POST", headers: headers, on: directPort).status, 403)
        }
        let auth = try request("/api/auth", method: "POST", headers: ["origin": directOrigin], body: Data("{\"token\":\"\(secret)\"}".utf8), on: directPort)
        XCTAssertEqual(auth.status, 200)
        XCTAssertNotNil(auth.headers["set-cookie"])
    }

    func testDirectFileRoutesRequireCookieAndMatchingOrigin() async throws {
        let directPort = try unusedPort()
        try await direct(directPort)
        let directOrigin = "http://127.0.0.1:\(directPort)"
        let body = payload(32 * 1024)
        try body.write(to: root.appendingPathComponent("download.bin"))
        for path in ["/api/files/upload", "/api/files/download?token=known"] {
            let response = try request(path, method: path.contains("upload") ? "POST" : "GET",
                                       headers: ["Origin": directOrigin], on: directPort)
            XCTAssertEqual(response.status, 401)
            XCTAssertEqual(response.json["authRequired"] as? Bool, true)
        }
        let cookie = "tr_direct=\(secret)"
        XCTAssertEqual(try request("/api/files/upload", method: "POST", headers: ["Cookie": cookie], on: directPort).status, 403)
        let uploaded = try request("/api/files/upload", method: "POST", headers: [
            "cookie": cookie, "origin": directOrigin, "x-filename": "direct.bin"
        ], body: body, on: directPort)
        XCTAssertEqual(uploaded.status, 200)
        XCTAssertEqual(uploaded.json["size"] as? Int, body.count)
        XCTAssertEqual(try Data(contentsOf: uploads.appendingPathComponent("direct.bin")), body)
        let downloaded = try request("/api/files/download?token=known", headers: ["Cookie": cookie], on: directPort)
        XCTAssertEqual(downloaded.status, 200)
        XCTAssertEqual(downloaded.body, body)
        XCTAssertEqual(try request("/api/files/download?token=unknown", headers: ["Cookie": cookie], on: directPort).status, 404)
    }

    func testDirectAuthRateLimitUsesPeerNotSpoofedForwardedFor() async throws {
        let directPort = try unusedPort()
        try await direct(directPort)
        for attempt in 0..<6 {
            let response = try request("/api/auth", method: "POST", headers: [
                "Origin": "http://127.0.0.1:\(directPort)", "X-Forwarded-For": "203.0.113.\(attempt)"
            ], body: Data("{\"token\":\"wrong\"}".utf8), on: directPort)
            XCTAssertEqual(response.status, attempt < 5 ? 401 : 429)
            XCTAssertEqual(response.json["authRequired"] as? Bool, true)
        }
    }

    func testChunkedJSONBodyLimits() async throws {
        let directPort = try unusedPort()
        try await direct(directPort)
        func post(_ path: String, port: UInt16, chunks: [String], ending: String = "0\r\n\r\n") throws -> WireResponse {
            let client = try TCPClient(port: port)
            let host = "127.0.0.1:\(port)"
            let extra = port == self.port ? "\(LocalKeyStore.headerName): \(server.localKey)\r\n" : ""
            try client.write("POST \(path) HTTP/1.1\r\nHost: \(host)\r\nOrigin: http://\(host)\r\n\(extra)Transfer-Encoding: chunked\r\n\r\n")
            for chunk in chunks {
                try client.write("\(String(chunk.utf8.count, radix: 16))\r\n\(chunk)\r\n")
            }
            try client.write(ending)
            return try client.response()
        }

        let json = "{\"token\":\"\(secret)\"}"
        XCTAssertEqual(try post("/api/auth", port: directPort, chunks: [json]).status, 200)
        XCTAssertEqual(try post("/api/auth", port: directPort, chunks: ["{}", String(repeating: " ", count: 4095)], ending: "").status, 413)
        XCTAssertEqual(try post("/api/auth", port: directPort, chunks: ["{"]).status, 400)
        let response = try post("/api/offer", port: port, chunks: ["{", "}"])
        XCTAssertEqual(response.status, 200)
        XCTAssertEqual(response.json["sha256"] as? String, digest(Data("{}".utf8)))
        XCTAssertEqual(try post("/api/offer", port: port, chunks: ["{}"], ending: "invalid\r\n").status, 400)
    }

    func testAPIBodySizeLimits() throws {
        let limit = 512 * 1024
        XCTAssertEqual(try request("/api/offer", method: "POST", headers: ["Origin": origin], body: payload(limit)).status, 200)
        XCTAssertEqual(try request("/api/offer", method: "POST", headers: ["Origin": origin], body: payload(limit + 1)).status, 413)
        let accepted = try request("/api/clipboard", method: "POST", headers: ["Origin": origin], body: payload(1024 * 1024))
        XCTAssertEqual(accepted.status, 200)
        XCTAssertEqual(accepted.json["size"] as? Int, 1024 * 1024)
        let clipboardLimit = 12 * 1024 * 1024 + 4096
        XCTAssertEqual(try request("/api/clipboard", method: "POST", headers: ["Origin": origin], body: payload(clipboardLimit)).status, 200)
        // Large bodies are rejected from their declared length before upload begins.
        XCTAssertEqual(try request("/api/clipboard", method: "POST", headers: ["Origin": origin, "Content-Length": String(clipboardLimit + 1)]).status, 413)
    }

    func testStaticRoutesMIMETypesHEADAndTraversal() throws {
        for path in ["/", "/display/1"] {
            let response = try request(path)
            XCTAssertEqual(response.status, 200)
            XCTAssertEqual(response.body, index)
            XCTAssertEqual(response.headers["content-type"], "text/html; charset=utf-8")
            XCTAssertEqual(response.headers["x-frame-options"], "DENY")
            XCTAssertEqual(response.headers["x-content-type-options"], "nosniff")
        }
        for (file, mime) in ["app.js": "text/javascript", "style.css": "text/css", "image.webp": "image/webp", "icon.png": "image/png", "icon.svg": "image/svg+xml", "app.webmanifest": "application/manifest+json"] {
            let response = try request("/\(file)")
            XCTAssertEqual(response.status, 200)
            XCTAssertEqual(response.headers["content-type"], mime)
            XCTAssertEqual(response.body, Data("fixture:\(file)".utf8))
            let head = try request("/\(file)", method: "HEAD")
            XCTAssertEqual(head.status, 200)
            XCTAssertTrue(head.body.isEmpty)
        }
        for path in ["/../Info.plist", "/%2e%2e/Info.plist", "/sub/file.js", "/missing.js"] {
            XCTAssertEqual(try request(path).status, 404, path)
        }
    }

    func testDirectHotPortSwapAndOccupiedPortRollback() async throws {
        let firstPort = try unusedPort()
        try await direct(firstPort)
        XCTAssertEqual(try request(on: firstPort).status, 200)
        let secondPort = try unusedPort()
        try await direct(secondPort)
        XCTAssertEqual(try request(on: secondPort).status, 200)
        XCTAssertThrowsError(try TCPClient(port: firstPort))
        let (occupiedFD, occupiedPort) = try reservePort()
        defer { Darwin.close(occupiedFD) }
        do {
            try await server.configureDirect(DirectNetworkConfig(enabled: true, port: occupiedPort, token: "replacement-token"))
            XCTFail("configuring an occupied port must throw")
        } catch {}
        XCTAssertEqual(try request("/api/state", headers: ["Cookie": "tr_direct=\(secret)"], on: secondPort).status, 200)
        XCTAssertEqual(try request("/api/state", headers: ["Cookie": "tr_direct=replacement-token"], on: secondPort).status, 401)
        try await server.configureDirect(DirectNetworkConfig())
        XCTAssertThrowsError(try TCPClient(port: secondPort))
        XCTAssertEqual(try request().status, 200)
    }


    func testAmbiguousAndInvalidFramingClosesBeforePipelinedSentinel() throws {
        let invalid = [
            "Content-Length: 1\r\nContent-Length: 2",
            "Content-Length: 1\r\nTransfer-Encoding: chunked",
            "Content-Length: -1", "Content-Length: 18446744073709551616",
            "Content-Length: invalid", "Transfer-Encoding: gzip"
        ]
        for fields in invalid {
            let client = try TCPClient(port: port)
            try client.write("POST /api/files/upload HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\nX-Filename: sentinel.bin\r\n\(fields)\r\n\r\nGET /api/status HTTP/1.1\r\nHost: \(authority)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\n\r\n")
            let response = try client.response()
            XCTAssertEqual(response.status, 400, fields)
            XCTAssertEqual(response.headers["connection"], "close")
            XCTAssertThrowsError(try client.response(), fields)
            XCTAssertFalse(FileManager.default.fileExists(atPath: uploads.appendingPathComponent("sentinel.bin").path))
        }
        XCTAssertEqual(try request("/api/status").status, 200)
    }

    func testCoalescedKeepAliveAndRejectedPostClosesWithUnreadBody() throws {
        let client = try TCPClient(port: port)
        let localHdr = "\(LocalKeyStore.headerName): \(server.localKey)\r\n"
        try client.write("GET /app.js HTTP/1.1\r\nHost: \(authority)\r\n\(localHdr)\r\nPOST /api/offer HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(localHdr)Content-Length: 3\r\n\r\nabcGET /api/status HTTP/1.1\r\nHost: \(authority)\r\n\(localHdr)Connection: close\r\n\r\n")
        XCTAssertEqual(try client.response().body, Data("fixture:app.js".utf8))
        XCTAssertEqual(try client.response().json["size"] as? Int, 3)
        XCTAssertEqual(try client.response().json["path"] as? String, "/api/status")
        XCTAssertThrowsError(try client.response())

        let rejected = try TCPClient(port: port)
        try rejected.write("POST /api/offer HTTP/1.1\r\nHost: \(authority)\r\nContent-Length: 3\r\n\r\nabcGET /api/status HTTP/1.1\r\nHost: \(authority)\r\n\r\n")
        let response = try rejected.response()
        XCTAssertEqual(response.status, 403)
        XCTAssertEqual(response.headers["connection"], "close")
        XCTAssertThrowsError(try rejected.response())
    }

    func testWrongEmptyAndRotatedDirectCookies() async throws {
        let directPort = try unusedPort()
        try await direct(directPort)
        for cookie in ["tr_direct=wrong", "tr_direct="] {
            XCTAssertEqual(try request("/api/state", headers: ["Cookie": cookie], on: directPort).status, 401)
        }
        try await server.configureDirect(DirectNetworkConfig(enabled: true, port: directPort, token: "rotated-token"))
        XCTAssertEqual(try request("/api/state", headers: ["Cookie": "tr_direct=\(secret)"], on: directPort).status, 401)
        let response = try request("/api/state", headers: ["Cookie": "tr_direct=rotated-token"], on: directPort)
        XCTAssertEqual(response.status, 200)
        XCTAssertEqual(response.json["token"] as? String, "rotated-token")
    }

    func testChunkedPrematureEOFCleansPartialFile() async throws {
        let client = try TCPClient(port: port)
        let file = uploads.appendingPathComponent("unterminated.bin")
        try client.write("POST /api/files/upload HTTP/1.1\r\nHost: \(authority)\r\nOrigin: \(origin)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\nX-Filename: unterminated.bin\r\nTransfer-Encoding: chunked\r\n\r\n10000\r\n")
        try client.write(payload(65536))
        try client.write("\r\n")
        for _ in 0..<100 {
            let attributes = try? FileManager.default.attributesOfItem(atPath: file.path)
            if attributes?[.size] as? Int == 65536 { break }
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertEqual(try FileManager.default.attributesOfItem(atPath: file.path)[.size] as? Int, 65536)
        client.close()
        for _ in 0..<100 {
            if !FileManager.default.fileExists(atPath: file.path) { break }
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: file.path))
        XCTAssertEqual(try request("/api/status").status, 200)
    }

    func testOversizedHeaderClosesAndFreshConnectionWorks() throws {
        let client = try TCPClient(port: port)
        try client.write("GET / HTTP/1.1\r\nHost: \(authority)\r\nX-Large: " + String(repeating: "a", count: 33000) + "\r\n\r\n")
        let response = try client.response()
        XCTAssertEqual(response.status, 431)
        XCTAssertEqual(response.headers["connection"], "close")
        XCTAssertThrowsError(try client.response())
        XCTAssertEqual(try request("/api/status").status, 200)
    }

    func testStalledDownloadAllowsOtherConnectionsAndReleasesFile() async throws {
        let file = root.appendingPathComponent("download.bin")
        FileManager.default.createFile(atPath: file.path, contents: nil)
        let handle = try FileHandle(forWritingTo: file)
        try handle.truncate(atOffset: 64 * 1024 * 1024)
        try handle.close()
        // Identify the file by device and inode so /var aliases resolve to the same file.
        var expected = stat()
        XCTAssertEqual(stat(file.path, &expected), 0)
        func openTransfers() -> Int {
            let size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, nil, 0)
            var descriptors = [proc_fdinfo](repeating: proc_fdinfo(), count: Int(size) / MemoryLayout<proc_fdinfo>.size + 16)
            let bytes = descriptors.withUnsafeMutableBytes {
                proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, $0.baseAddress, Int32($0.count))
            }
            return descriptors.prefix(Int(max(0, bytes)) / MemoryLayout<proc_fdinfo>.size).reduce(0) { count, descriptor in
                var info = stat()
                return count + (fstat(descriptor.proc_fd, &info) == 0 && info.st_dev == expected.st_dev && info.st_ino == expected.st_ino ? 1 : 0)
            }
        }
        let client = try TCPClient(port: port)
        try client.write("GET /api/files/download?token=known HTTP/1.1\r\nHost: \(authority)\r\n\(LocalKeyStore.headerName): \(server.localKey)\r\n\r\n")
        XCTAssertTrue(client.readable(milliseconds: 1000))
        XCTAssertEqual(try client.response(head: true).status, 200)
        for _ in 0..<100 {
            if openTransfers() > 0 { break }
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertEqual(openTransfers(), 1)
        let start = Date()
        XCTAssertEqual(try request("/api/status").status, 200)
        XCTAssertLessThan(Date().timeIntervalSince(start), 2)
        XCTAssertEqual(openTransfers(), 1, "download must remain stalled while status completes")
        client.close(reset: true)
        for _ in 0..<100 {
            if openTransfers() == 0 { break }
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertEqual(openTransfers(), 0)
        XCTAssertEqual(try request("/api/status").status, 200)
    }

    func testTwentyConcurrentMixedRequests() async throws {
        let base = origin
        let directory = uploads!
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpMaximumConnectionsPerHost = 20
        configuration.httpAdditionalHeaders = [LocalKeyStore.headerName: server.localKey]
        let session = URLSession(configuration: configuration)
        defer { session.invalidateAndCancel() }
        try await withThrowingTaskGroup(of: Void.self) { group in
            for i in 0..<20 {
                group.addTask {
                    let upload = i % 3 == 2
                    let path = i % 3 == 0 ? "/style.css" : (upload ? "/api/files/upload" : "/api/state")
                    var request = URLRequest(url: URL(string: base + path)!)
                    let body = upload ? payload(128 * 1024 + i) : Data()
                    if upload {
                        request.httpMethod = "POST"
                        request.httpBody = body
                        request.setValue(base, forHTTPHeaderField: "Origin")
                        request.setValue("concurrent-\(i).bin", forHTTPHeaderField: "X-Filename")
                    }
                    let (data, response) = try await session.data(for: request)
                    XCTAssertEqual((response as? HTTPURLResponse)?.statusCode, 200)
                    if upload {
                        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
                        XCTAssertEqual(json["size"] as? Int, body.count)
                        XCTAssertEqual(digest(try Data(contentsOf: directory.appendingPathComponent("concurrent-\(i).bin"))), digest(body))
                    } else if i % 3 == 0 {
                        XCTAssertEqual(data, Data("fixture:style.css".utf8))
                    } else {
                        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
                        XCTAssertEqual(json["path"] as? String, "/api/state")
                    }
                }
            }
            try await group.waitForAll()
        }
    }

    func testDynamicAppleTouchIconRenderedFromIcns() async throws {
        // Locate Packaging/TailRemote.icns relative to this test file.
        let icnsURL = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent() // HostHTTPServerTests
            .deletingLastPathComponent() // Tests
            .deletingLastPathComponent() // macos
            .appendingPathComponent("Packaging/TailRemote.icns")
        XCTAssertTrue(FileManager.default.fileExists(atPath: icnsURL.path))

        let rendered = try XCTUnwrap(HostHTTPServer.renderAppleTouchIconPNG(from: icnsURL))
        // Verify PNG magic signature and exact 180x180 IHDR dimensions.
        let pngMagic = Data([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A])
        XCTAssertEqual(rendered.prefix(8), pngMagic)
        let width = rendered.subdata(in: 16..<20).withUnsafeBytes { $0.load(as: UInt32.self).bigEndian }
        let height = rendered.subdata(in: 20..<24).withUnsafeBytes { $0.load(as: UInt32.self).bigEndian }
        XCTAssertEqual(width, 180)
        XCTAssertEqual(height, 180)

        // Verify HTTP fallback serves /icon-180.png with image/png + Cache-Control when absent on disk.
        try await withServer(appleTouchIconProvider: { rendered }) { _, iconPort in
            let response = try request("/icon-180.png", on: iconPort)
            XCTAssertEqual(response.status, 200)
            XCTAssertEqual(response.headers["content-type"], "image/png")
            XCTAssertEqual(response.headers["cache-control"], "public, max-age=86400")
            XCTAssertEqual(response.body, rendered)
        }
    }
}
