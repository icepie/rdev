import Darwin
import Foundation
import Security
import XCTest
@testable import TailRemote

final class PrivilegedInputDaemonTests: XCTestCase {
    func testIsAuthorizedPeerUID() {
        XCTAssertTrue(PrivilegedInputDaemon.isAuthorizedPeerUID(501, consoleUID: 501, hasConsoleUser: true))
        XCTAssertFalse(PrivilegedInputDaemon.isAuthorizedPeerUID(502, consoleUID: 501, hasConsoleUser: true))
        XCTAssertTrue(PrivilegedInputDaemon.isAuthorizedPeerUID(0, consoleUID: 501, hasConsoleUser: true))
        XCTAssertTrue(PrivilegedInputDaemon.isAuthorizedPeerUID(0, consoleUID: 0, hasConsoleUser: false))
        XCTAssertFalse(PrivilegedInputDaemon.isAuthorizedPeerUID(501, consoleUID: 0, hasConsoleUser: false))
        XCTAssertFalse(PrivilegedInputDaemon.isAuthorizedPeerUID(501, consoleUID: 501, hasConsoleUser: false))
    }

    private static func makeKeyDown(_ code: String, mods: UInt8 = 0) -> Data {
        let bytes = Array(code.utf8)
        return Data([0x05, mods, 0x00, UInt8(bytes.count)] + bytes)
    }

    private static func makeText(_ text: String) -> Data {
        let bytes = Array(text.utf8)
        var data = Data([0x07])
        var lenLE = UInt16(bytes.count).littleEndian
        withUnsafeBytes(of: &lenLE) { data.append(contentsOf: $0) }
        data.append(contentsOf: bytes)
        return data
    }

    func testBuildForwardLineRoundTripsValidBinaryPayload() throws {
        let payload = Self.makeKeyDown("KeyA", mods: 2)
        let line = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(
            sessionID: "session-1",
            display: 42,
            data: payload
        ))

        XCTAssertTrue(line.hasSuffix("\n"))
        let body = String(line.dropLast())
        XCTAssertFalse(body.contains("\n"))
        XCTAssertFalse(body.contains("\r"))

        let outer = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(body.utf8)) as? [String: Any])
        XCTAssertEqual(outer["session"] as? String, "session-1")
        XCTAssertEqual((outer["display"] as? NSNumber)?.uint32Value, 42)
        XCTAssertNil(outer["payload"])
        let b64 = try XCTUnwrap(outer["payloadB64"] as? String)
        XCTAssertEqual(Data(base64Encoded: b64), payload)
    }

    func testBuildForwardLineRejectsJSONAndMalformedBinary() {
        XCTAssertNil(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Data(#"{"type":"key","action":"down","code":"KeyA"}"#.utf8)
        ))
        XCTAssertNil(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Data("{\"type\":\"key\"}\n{\"session\":\"victim\",\"action\":\"release\"}".utf8)
        ))
        XCTAssertNil(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Data([0x05, 0x00, 0x00, 0x04, 0x4B])
        ))
        XCTAssertNil(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Data()
        ))
    }

    func testBuildForwardLineEscapesNewlinesInSessionIDAndForwardsBinaryText() throws {
        let payload = Self.makeText("line1\nline2\rline3")
        let line = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1\"\n{\"action\":\"release\"}",
            display: 7,
            data: payload
        ))

        XCTAssertTrue(line.hasSuffix("\n"))
        let body = String(line.dropLast())
        XCTAssertFalse(body.contains("\n"))
        XCTAssertFalse(body.contains("\r"))

        let outer = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(body.utf8)) as? [String: Any])
        XCTAssertEqual(outer["session"] as? String, "s1\"\n{\"action\":\"release\"}")
        let b64 = try XCTUnwrap(outer["payloadB64"] as? String)
        XCTAssertEqual(Data(base64Encoded: b64), payload)
    }

    func testProcessClientStreamRejectsDispatchReleasesHeldAndClosesAfterConsoleUserSwitch() throws {
        var fds: [Int32] = [-1, -1]
        XCTAssertEqual(socketpair(AF_UNIX, SOCK_STREAM, 0, &fds), 0)
        let serverFD = fds[0]
        let clientFD = fds[1]
        defer { Darwin.close(clientFD) }

        let stateLock = NSLock()
        var activeConsoleUID: uid_t = 501
        var dispatchedPayloads: [Data] = []
        var releaseAllCount = 0

        let firstDispatched = expectation(description: "first frame dispatched")
        let streamClosed = expectation(description: "client stream closed after user switch")

        DispatchQueue.global(qos: .userInitiated).async {
            PrivilegedInputDaemon.processClientStream(
                fd: serverFD,
                peerUID: 501,
                isAuthorized: { peerUID in
                    let currentConsoleUID = stateLock.withLock { activeConsoleUID }
                    return PrivilegedInputDaemon.isAuthorizedPeerUID(
                        peerUID,
                        consoleUID: currentConsoleUID,
                        hasConsoleUser: true
                    )
                },
                onRelease: { _ in },
                onDispatch: { _, _, payload in
                    stateLock.withLock {
                        dispatchedPayloads.append(payload)
                    }
                    firstDispatched.fulfill()
                },
                onReleaseAll: {
                    stateLock.withLock {
                        releaseAllCount += 1
                    }
                }
            )
            streamClosed.fulfill()
        }

        let firstLine = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Self.makeKeyDown("KeyA")
        ))
        let firstBytes = Array(firstLine.utf8)
        XCTAssertEqual(Darwin.write(clientFD, firstBytes, firstBytes.count), firstBytes.count)
        wait(for: [firstDispatched], timeout: 2.0)

        stateLock.withLock {
            activeConsoleUID = 502
        }

        let secondLine = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Self.makeKeyDown("KeyB")
        ))
        let secondBytes = Array(secondLine.utf8)
        XCTAssertEqual(Darwin.write(clientFD, secondBytes, secondBytes.count), secondBytes.count)
        wait(for: [streamClosed], timeout: 2.0)

        let (dispatchedCount, releases) = stateLock.withLock { (dispatchedPayloads.count, releaseAllCount) }
        XCTAssertEqual(dispatchedCount, 1)
        XCTAssertEqual(releases, 1)

        var eofByte: UInt8 = 0
        XCTAssertEqual(Darwin.read(clientFD, &eofByte, 1), 0)
    }

    func testIdleClientRevokedReleasesHeldAndDisconnectsWithoutNewBytes() throws {
        var fds: [Int32] = [-1, -1]
        XCTAssertEqual(socketpair(AF_UNIX, SOCK_STREAM, 0, &fds), 0)
        let serverFD = fds[0]
        let clientFD = fds[1]
        defer { Darwin.close(clientFD) }

        let registry = PrivilegedInputDaemon.ActiveClientRegistry()
        let stateLock = NSLock()
        var activeConsoleUID: uid_t = 501
        var dispatchedCount = 0
        var releaseAllCount = 0

        let firstDispatched = expectation(description: "initial key-down dispatched")
        let streamClosed = expectation(description: "idle client disconnected on revocation")

        DispatchQueue.global(qos: .userInitiated).async {
            PrivilegedInputDaemon.processClientStream(
                fd: serverFD,
                peerUID: 501,
                registry: registry,
                isAuthorized: { peerUID in
                    let currentConsoleUID = stateLock.withLock { activeConsoleUID }
                    return PrivilegedInputDaemon.isAuthorizedPeerUID(
                        peerUID,
                        consoleUID: currentConsoleUID,
                        hasConsoleUser: true
                    )
                },
                onRelease: { _ in },
                onDispatch: { _, _, _ in
                    stateLock.withLock {
                        dispatchedCount += 1
                    }
                    firstDispatched.fulfill()
                },
                onReleaseAll: {
                    stateLock.withLock {
                        releaseAllCount += 1
                    }
                }
            )
            streamClosed.fulfill()
        }

        let keyDownLine = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Self.makeKeyDown("ShiftLeft")
        ))
        let bytes = Array(keyDownLine.utf8)
        XCTAssertEqual(Darwin.write(clientFD, bytes, bytes.count), bytes.count)
        wait(for: [firstDispatched], timeout: 2.0)

        stateLock.withLock {
            activeConsoleUID = 502
        }
        let revoked = registry.revokeUnauthorized { peerUID in
            PrivilegedInputDaemon.isAuthorizedPeerUID(peerUID, consoleUID: 502, hasConsoleUser: true)
        }
        XCTAssertEqual(revoked, [serverFD])

        wait(for: [streamClosed], timeout: 2.0)

        let (dispatched, releases) = stateLock.withLock { (dispatchedCount, releaseAllCount) }
        XCTAssertEqual(dispatched, 1)
        XCTAssertEqual(releases, 1)

        var eofByte: UInt8 = 0
        XCTAssertEqual(Darwin.read(clientFD, &eofByte, 1), 0)
    }

    func testIsBinaryReplacedDetectsAtomicReplaceUnchangedMissingAndSignatureGate() throws {
        let fm = FileManager.default
        let tempRoot = fm.temporaryDirectory.appendingPathComponent("tr-daemon-id-\(UUID().uuidString)")
        let contentsDir = tempRoot.appendingPathComponent("TailRemote.app/Contents")
        let macosDir = contentsDir.appendingPathComponent("MacOS")
        let execURL = macosDir.appendingPathComponent("TailRemote")
        let plistURL = contentsDir.appendingPathComponent("Info.plist")
        try fm.createDirectory(at: macosDir, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: tempRoot) }

        try Data("v1".utf8).write(to: execURL)
        let writePlist: (String) throws -> Void = { version in
            let data = try PropertyListSerialization.data(
                fromPropertyList: ["CFBundleShortVersionString": version],
                format: .xml,
                options: 0
            )
            try data.write(to: plistURL, options: .atomic)
        }
        try writePlist("2.4.0")

        let startup = try XCTUnwrap(PrivilegedInputDaemon.BinaryIdentity.capture(atPath: execURL.path))
        XCTAssertEqual(startup.bundleVersion, "2.4.0")

        var verifyCalls = 0
        XCTAssertFalse(PrivilegedInputDaemon.isBinaryReplaced(
            startup: startup,
            executablePath: execURL.path,
            verifySignature: { _ in
                verifyCalls += 1
                return true
            }
        ))
        XCTAssertEqual(verifyCalls, 0)

        let stagedURL = macosDir.appendingPathComponent("TailRemote.new")
        try Data("v2".utf8).write(to: stagedURL)
        XCTAssertEqual(rename(stagedURL.path, execURL.path), 0)

        XCTAssertTrue(PrivilegedInputDaemon.isBinaryReplaced(
            startup: startup,
            executablePath: execURL.path,
            verifySignature: { _ in true }
        ))
        XCTAssertFalse(PrivilegedInputDaemon.isBinaryReplaced(
            startup: startup,
            executablePath: execURL.path,
            verifySignature: { _ in false }
        ))

        let postReplace = try XCTUnwrap(PrivilegedInputDaemon.BinaryIdentity.capture(atPath: execURL.path))
        try writePlist("2.4.1")
        XCTAssertTrue(PrivilegedInputDaemon.isBinaryReplaced(
            startup: postReplace,
            executablePath: execURL.path,
            verifySignature: { _ in true }
        ))

        try fm.removeItem(at: execURL)
        XCTAssertFalse(PrivilegedInputDaemon.isBinaryReplaced(
            startup: startup,
            executablePath: execURL.path,
            verifySignature: { _ in true }
        ))
        XCTAssertNil(PrivilegedInputDaemon.BinaryIdentity.capture(atPath: ""))
    }

    private func bindUnixServer(at path: String) -> Int32 {
        unlink(path)
        let fd = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { return -1 }
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let maxLen = MemoryLayout.size(ofValue: addr.sun_path)
        _ = withUnsafeMutablePointer(to: &addr.sun_path.0) { ptr in
            path.withCString { cstr in
                strncpy(ptr, cstr, maxLen - 1)
            }
        }
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        guard bound == 0, Darwin.listen(fd, 4) == 0 else {
            Darwin.close(fd)
            return -1
        }
        return fd
    }

    private func readOneLine(from fd: Int32) -> String? {
        var buffer = Data()
        var byte: UInt8 = 0
        while Darwin.read(fd, &byte, 1) == 1 {
            buffer.append(byte)
            if byte == 0x0A {
                return String(data: buffer, encoding: .utf8)
            }
        }
        return nil
    }

    func testPrivilegedInputClientReconnectsAfterDaemonRespawn() throws {
        let sockPath = "/tmp/tr-daemon-\(UInt32.random(in: 10000...99999)).sock"
        defer { unlink(sockPath) }

        let server1 = bindUnixServer(at: sockPath)
        XCTAssertGreaterThanOrEqual(server1, 0)

        let client = PrivilegedInputClient(socketPath: sockPath)
        let payload1 = Self.makeKeyDown("KeyA")
        let firstReceived = expectation(description: "first server received event")
        var accepted1: Int32 = -1
        DispatchQueue.global(qos: .userInitiated).async {
            accepted1 = Darwin.accept(server1, nil, nil)
            if accepted1 >= 0, let line = self.readOneLine(from: accepted1),
               line.contains(payload1.base64EncodedString()) {
                firstReceived.fulfill()
            }
        }

        XCTAssertTrue(client.forward(sessionID: "s1", display: 1, data: payload1))
        wait(for: [firstReceived], timeout: 2.0)

        Darwin.close(accepted1)
        Darwin.close(server1)
        unlink(sockPath)

        let droppedPayload = Self.makeKeyDown("KeyB")
        XCTAssertFalse(client.forward(sessionID: "s1", display: 1, data: droppedPayload))

        let server2 = bindUnixServer(at: sockPath)
        XCTAssertGreaterThanOrEqual(server2, 0)
        defer { Darwin.close(server2) }

        let payload3 = Self.makeKeyDown("KeyC")
        let secondReceived = expectation(description: "respawned server received event")
        var accepted2: Int32 = -1
        DispatchQueue.global(qos: .userInitiated).async {
            accepted2 = Darwin.accept(server2, nil, nil)
            if accepted2 >= 0, let line = self.readOneLine(from: accepted2),
               line.contains(payload3.base64EncodedString()) {
                secondReceived.fulfill()
            }
        }

        XCTAssertTrue(client.forward(sessionID: "s1", display: 1, data: payload3))
        wait(for: [secondReceived], timeout: 2.0)

        Darwin.close(accepted2)
        let keyD = Self.makeKeyDown("KeyD")
        let thirdReceived = expectation(description: "immediate reconnect retry received event")
        DispatchQueue.global(qos: .userInitiated).async {
            let accepted3 = Darwin.accept(server2, nil, nil)
            defer { if accepted3 >= 0 { Darwin.close(accepted3) } }
            if accepted3 >= 0, let line = self.readOneLine(from: accepted3),
               line.contains(keyD.base64EncodedString()) {
                thirdReceived.fulfill()
            }
        }

        XCTAssertTrue(client.forward(sessionID: "s1", display: 1, data: keyD))
        wait(for: [thirdReceived], timeout: 2.0)
    }

    func testVerifyOnDiskCodeSignatureUsesPreCapturedRequirementAfterOriginalRemoved() throws {
        let fm = FileManager.default
        let tempDir = fm.temporaryDirectory.appendingPathComponent("tr-sig-\(UUID().uuidString)")
        try fm.createDirectory(at: tempDir, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: tempDir) }

        let origURL = tempDir.appendingPathComponent("orig")
        let replacementURL = tempDir.appendingPathComponent("replacement")
        let wrongIDURL = tempDir.appendingPathComponent("wrong-id")
        let sourceBin = URL(fileURLWithPath: "/usr/bin/true")
        try fm.copyItem(at: sourceBin, to: origURL)
        try fm.copyItem(at: sourceBin, to: replacementURL)
        try fm.copyItem(at: sourceBin, to: wrongIDURL)

        let sign: (URL, String) throws -> Void = { url, identifier in
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
            proc.arguments = ["--force", "--sign", "-", "--identifier", identifier, url.path]
            try proc.run()
            proc.waitUntilExit()
            XCTAssertEqual(proc.terminationStatus, 0)
        }
        try sign(origURL, "com.reddawn.tailremote.test.refresh")
        try sign(replacementURL, "com.reddawn.tailremote.test.refresh")
        try sign(wrongIDURL, "com.reddawn.tailremote.test.other")

        var preCapturedReq: SecRequirement?
        let status = SecRequirementCreateWithString(
            #"identifier "com.reddawn.tailremote.test.refresh""# as CFString,
            [],
            &preCapturedReq
        )
        XCTAssertEqual(status, errSecSuccess)
        let requirement = try XCTUnwrap(preCapturedReq)

        // Remove original binary before verifying replacement with the pre-captured requirement.
        try fm.removeItem(at: origURL)

        XCTAssertTrue(PrivilegedInputDaemon.verifyOnDiskCodeSignature(
            atPath: replacementURL.path,
            requirement: requirement
        ))
        XCTAssertFalse(PrivilegedInputDaemon.verifyOnDiskCodeSignature(
            atPath: wrongIDURL.path,
            requirement: requirement
        ))
        XCTAssertFalse(PrivilegedInputDaemon.verifyOnDiskCodeSignature(
            atPath: replacementURL.path,
            requirement: nil
        ))
    }

    func testRefreshShutdownDrainsActiveClientReleaseAllBeforeExit() throws {
        let sockPath = "/tmp/tr-drain-\(UInt32.random(in: 10000...99999)).sock"
        let serverFD = bindUnixServer(at: sockPath)
        XCTAssertGreaterThanOrEqual(serverFD, 0)
        defer { unlink(sockPath) }

        var fds: [Int32] = [-1, -1]
        XCTAssertEqual(socketpair(AF_UNIX, SOCK_STREAM, 0, &fds), 0)
        let workerFD = fds[0]
        let peerFD = fds[1]
        defer { Darwin.close(peerFD) }

        let registry = PrivilegedInputDaemon.ActiveClientRegistry()
        let clientGroup = DispatchGroup()
        let orderLock = NSLock()
        var events: [String] = []

        let keyDownDispatched = expectation(description: "key-down dispatched")
        let shutdownCompleted = expectation(description: "refresh shutdown completed")

        clientGroup.enter()
        DispatchQueue.global(qos: .userInitiated).async {
            defer { clientGroup.leave() }
            PrivilegedInputDaemon.processClientStream(
                fd: workerFD,
                peerUID: 501,
                registry: registry,
                isAuthorized: { _ in true },
                onRelease: { _ in },
                onDispatch: { _, _, _ in
                    keyDownDispatched.fulfill()
                },
                onReleaseAll: {
                    usleep(120_000)
                    DispatchQueue.main.sync {
                        usleep(30_000)
                        orderLock.withLock { events.append("releaseAll") }
                    }
                }
            )
        }

        let keyDownLine = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Self.makeKeyDown("ShiftLeft")
        ))
        let bytes = Array(keyDownLine.utf8)
        XCTAssertEqual(Darwin.write(peerFD, bytes, bytes.count), bytes.count)
        wait(for: [keyDownDispatched], timeout: 2.0)

        DispatchQueue.global(qos: .userInitiated).async {
            PrivilegedInputDaemon.performRefreshShutdown(
                serverFD: serverFD,
                incomingFD: -1,
                socketPath: sockPath,
                registry: registry,
                clientGroup: clientGroup,
                onExit: {
                    orderLock.withLock { events.append("exit") }
                    shutdownCompleted.fulfill()
                }
            )
        }

        wait(for: [shutdownCompleted], timeout: 3.0)
        let recorded = orderLock.withLock { events }
        XCTAssertEqual(recorded, ["releaseAll", "exit"])
        XCTAssertFalse(FileManager.default.fileExists(atPath: sockPath))
    }

    func testLargeBinaryTextFrameAcceptedOverDaemonSocket() throws {
        var fds: [Int32] = [-1, -1]
        XCTAssertEqual(Darwin.socketpair(AF_UNIX, SOCK_STREAM, 0, &fds), 0)
        let serverFD = fds[0]
        let clientFD = fds[1]
        defer { Darwin.close(clientFD) }

        let largeText = String(repeating: "a", count: 50_000)
        let textBytes = Array(largeText.utf8)
        var frame = Data(capacity: 3 + textBytes.count)
        frame.append(0x07)
        var leLen = UInt16(textBytes.count).littleEndian
        withUnsafeBytes(of: &leLen) { frame.append(contentsOf: $0) }
        frame.append(contentsOf: textBytes)

        let line = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(sessionID: "s-large", display: 1, data: frame))
        XCTAssertGreaterThan(line.utf8.count, 65_536)

        let dispatched = expectation(description: "large binary text frame dispatched")
        var receivedData: Data?
        DispatchQueue.global(qos: .userInitiated).async {
            PrivilegedInputDaemon.processClientStream(
                fd: serverFD,
                peerUID: getuid(),
                isAuthorized: { _ in true },
                onRelease: { _ in },
                onDispatch: { _, _, data in
                    receivedData = data
                    dispatched.fulfill()
                },
                onReleaseAll: {}
            )
        }

        let wireBytes = Array(line.utf8)
        var offset = 0
        while offset < wireBytes.count {
            let n = wireBytes.withUnsafeBytes { raw in
                Darwin.write(clientFD, raw.baseAddress!.advanced(by: offset), wireBytes.count - offset)
            }
            XCTAssertGreaterThan(n, 0)
            offset += n
        }
        Darwin.shutdown(clientFD, SHUT_WR)

        wait(for: [dispatched], timeout: 3.0)
        XCTAssertEqual(receivedData, frame)
    }
}
