import Darwin
import Foundation
import XCTest
@testable import TailRemote

final class TailscaleProxyPeerTests: XCTestCase {
    func testParseNetstatEstablishedLoopbackPIDMatchesAndRejectsNonEstablished() {
        let sample = """
        Active Internet connections (including servers)
        Proto Recv-Q Send-Q  Local Address          Foreign Address        (state)          rxbytes      txbytes  rhiwat  shiwat          process:pid    state
        tcp4       0      0  127.0.0.1.17581        127.0.0.1.62008        ESTABLISHED      1823038       677675  367618  171564       TailRemote:14408  00102
        tcp4       0      0  127.0.0.1.62008        127.0.0.1.17581        ESTABLISHED      1490082       877927  296640  146988 io.tailscale.ipn:892    00182
        tcp4       0      0  127.0.0.1.62009        127.0.0.1.17581        FIN_WAIT_2             0            0  131072  131072 io.tailscale.ipn:892    00182
        tcp4       0      0  127.0.0.1.62010        127.0.0.1.17581        TIME_WAIT              0            0  131072  131072 io.tailscale.ipn:892    00182
        tcp4       0      0  192.168.3.4.62011      127.0.0.1.17581        ESTABLISHED            0            0  131072  131072 io.tailscale.ipn:892    00182
        tcp6       0      0  ::1.62012              ::1.17581              ESTABLISHED            0            0  131072  131072       tailscaled:901    00182
        tcp4       0      0  127.0.0.1.62013        127.0.0.1.17581        ESTABLISHED            0            0  131072  131072              902          00182
        tcp4       0      0  127.0.0.1.62014        127.0.0.1.17581        ESTABLISHED            0            0  131072  131072     bad:892 x:35722       00182
        tcp4       0      0  127.0.0.1.62015        127.0.0.1.17581        ESTABLISHED            0            0  131072  131072     bad:892 x :35723      00182
        """

        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62008, serverPort: 17581),
            892
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62012, serverPort: 17581),
            901
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62013, serverPort: 17581),
            902
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62014, serverPort: 17581),
            35722
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62015, serverPort: 17581),
            35723
        )

        let fullMacOS27Sample = """
        Active Internet connections (including servers)
        Proto Recv-Q Send-Q  Local Address          Foreign Address        (state)          rxbytes      txbytes  rhiwat  shiwat          process:pid    state  options           gencnt    flags   flags1 usecnt rtncnt fltrs
        tcp4       0      0  127.0.0.1.62016        127.0.0.1.17581        ESTABLISHED          780           78  408000  146988       bad:892 x:35724  00102 00000104 000000000a104a43 00000081 01000800      2      0 000000
        """
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(fullMacOS27Sample, clientPort: 62016, serverPort: 17581),
            35724
        )

        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62009, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62010, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62011, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62099, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID("", clientPort: 62008, serverPort: 17581)
        )
    }

    func testUnownedLoopbackSocketFailsClosed() {
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "127.0.0.1", clientPort: 65431, serverPort: 65432)
        )
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "192.168.1.20", clientPort: 62008, serverPort: 17581)
        )
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "127.0.0.1", clientPort: 0, serverPort: 17581)
        )
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "127.0.0.1", clientPort: 62008, serverPort: 0)
        )
    }

    func testTailscaleCodeRequirementCompilesAndRejectsNonTailscaleBinaries() {
        XCTAssertTrue(TailscaleProxyPeer.hasCompiledTailscaleRequirement)
        XCTAssertFalse(TailscaleProxyPeer.matchesTailscaleCodeRequirement(path: "/usr/bin/curl"))
        XCTAssertFalse(TailscaleProxyPeer.matchesTailscaleCodeRequirement(path: "/Applications/Safari.app"))
        XCTAssertFalse(TailscaleProxyPeer.isTrustedTailscalePID(getpid()))
        if FileManager.default.fileExists(atPath: "/Applications/Tailscale.app") {
            XCTAssertTrue(TailscaleProxyPeer.matchesTailscaleCodeRequirement(path: "/Applications/Tailscale.app"))
        }
    }

    func testRealSameUserLoopbackConnectionAndCloseRaceAreRejected() throws {
        let serverFD = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        XCTAssertGreaterThanOrEqual(serverFD, 0)
        defer { Darwin.close(serverFD) }

        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_addr = in_addr(s_addr: INADDR_LOOPBACK.bigEndian)
        addr.sin_port = 0

        let bindResult = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(serverFD, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        XCTAssertEqual(bindResult, 0)
        XCTAssertEqual(Darwin.listen(serverFD, 4), 0)

        var boundAddr = sockaddr_in()
        var boundLen = socklen_t(MemoryLayout<sockaddr_in>.size)
        let sockNameResult = withUnsafeMutablePointer(to: &boundAddr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.getsockname(serverFD, $0, &boundLen)
            }
        }
        XCTAssertEqual(sockNameResult, 0)
        let serverPort = UInt16(bigEndian: boundAddr.sin_port)

        // Same-process loopback connection must be rejected while open and after close.
        let selfClientFD = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        XCTAssertGreaterThanOrEqual(selfClientFD, 0)
        let connectResult = withUnsafePointer(to: &boundAddr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(selfClientFD, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        XCTAssertEqual(connectResult, 0)

        var peerAddr = sockaddr_in()
        var peerLen = socklen_t(MemoryLayout<sockaddr_in>.size)
        let acceptedSelfFD = withUnsafeMutablePointer(to: &peerAddr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.accept(serverFD, $0, &peerLen)
            }
        }
        XCTAssertGreaterThanOrEqual(acceptedSelfFD, 0)
        let selfClientPort = UInt16(bigEndian: peerAddr.sin_port)

        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(
                clientIP: "127.0.0.1",
                clientPort: selfClientPort,
                serverPort: serverPort
            )
        )
        Darwin.close(selfClientFD)
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(
                clientIP: "127.0.0.1",
                clientPort: selfClientPort,
                serverPort: serverPort
            )
        )
        Darwin.close(acceptedSelfFD)

        // Separate same-user process loopback connection must be rejected while open and after abrupt close.
        let child = Process()
        child.executableURL = URL(fileURLWithPath: "/usr/bin/curl")
        child.arguments = [
            "-sS", "--max-time", "5",
            "-H", "X-Forwarded-For: 100.64.0.1",
            "http://127.0.0.1:\(serverPort)/"
        ]
        child.standardOutput = FileHandle.nullDevice
        child.standardError = FileHandle.nullDevice
        try child.run()
        defer {
            if child.isRunning {
                child.terminate()
            }
            child.waitUntilExit()
        }

        var childPeer = sockaddr_in()
        var childPeerLen = socklen_t(MemoryLayout<sockaddr_in>.size)
        let acceptedChildFD = withUnsafeMutablePointer(to: &childPeer) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.accept(serverFD, $0, &childPeerLen)
            }
        }
        XCTAssertGreaterThanOrEqual(acceptedChildFD, 0)
        defer { Darwin.close(acceptedChildFD) }
        let childClientPort = UInt16(bigEndian: childPeer.sin_port)

        var reqBuf = [UInt8](repeating: 0, count: 512)
        _ = Darwin.recv(acceptedChildFD, &reqBuf, reqBuf.count, 0)

        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(
                clientIP: "127.0.0.1",
                clientPort: childClientPort,
                serverPort: serverPort
            )
        )

        child.terminate()
        child.waitUntilExit()

        XCTAssertEqual(
            TailscaleProxyPeer.lookupLoopbackClientSocket(clientPort: childClientPort, serverPort: serverPort),
            .notFound
        )
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(
                clientIP: "127.0.0.1",
                clientPort: childClientPort,
                serverPort: serverPort
            )
        )
    }

    func testEvaluateLoopbackProxyRestrictedPCBFallbackAndCloseRace() {
        let clientPort: UInt16 = 62008
        let serverPort: UInt16 = 17581
        let myUID: uid_t = 501

        // Restricted PCB + same-user signed Tailscale PID (MAS IPNExtension).
        XCTAssertTrue(
            TailscaleProxyPeer.evaluateLoopbackProxy(
                clientPort: clientPort,
                serverPort: serverPort,
                currentUID: myUID,
                pcbLookup: { .restrictedServerEstablished },
                findSameUserPID: { 4242 },
                isSignedTailscalePID: { $0 == 4242 },
                isTrustedPID: { _ in false },
                hasRootDaemon: { false },
                runNetstat: { .unavailable }
            )
        )

        // Restricted PCB + same-user non-Tailscale PID must be rejected even if root daemon exists.
        XCTAssertFalse(
            TailscaleProxyPeer.evaluateLoopbackProxy(
                clientPort: clientPort,
                serverPort: serverPort,
                currentUID: myUID,
                pcbLookup: { .restrictedServerEstablished },
                findSameUserPID: { 4243 },
                isSignedTailscalePID: { _ in false },
                isTrustedPID: { _ in true },
                hasRootDaemon: { true },
                runNetstat: { .unavailable }
            )
        )

        // Restricted PCB + root Tailscale daemon + empty netstat + socket stays ESTABLISHED.
        XCTAssertTrue(
            TailscaleProxyPeer.evaluateLoopbackProxy(
                clientPort: clientPort,
                serverPort: serverPort,
                currentUID: myUID,
                pcbLookup: { .restrictedServerEstablished },
                findSameUserPID: { nil },
                isSignedTailscalePID: { _ in false },
                isTrustedPID: { _ in false },
                hasRootDaemon: { true },
                runNetstat: { .unavailable }
            )
        )

        // Restricted PCB + close race: socket leaves ESTABLISHED before post-scan re-check.
        var pcbCalls = 0
        XCTAssertFalse(
            TailscaleProxyPeer.evaluateLoopbackProxy(
                clientPort: clientPort,
                serverPort: serverPort,
                currentUID: myUID,
                pcbLookup: {
                    pcbCalls += 1
                    return pcbCalls == 1 ? .restrictedServerEstablished : .notFound
                },
                findSameUserPID: { nil },
                isSignedTailscalePID: { _ in false },
                isTrustedPID: { _ in false },
                hasRootDaemon: { true },
                runNetstat: { .unavailable }
            )
        )

        // Restricted PCB + no root Tailscale daemon + no same-user PID must fail closed.
        XCTAssertFalse(
            TailscaleProxyPeer.evaluateLoopbackProxy(
                clientPort: clientPort,
                serverPort: serverPort,
                currentUID: myUID,
                pcbLookup: { .restrictedServerEstablished },
                findSameUserPID: { nil },
                isSignedTailscalePID: { _ in false },
                isTrustedPID: { _ in false },
                hasRootDaemon: { false },
                runNetstat: { .unavailable }
            )
        )

        // Restricted PCB + working netstat without a matching entry must fail closed.
        let nonMatchingNetstat = """
        Active Internet connections (including servers)
        Proto Recv-Q Send-Q  Local Address          Foreign Address        (state)          rxbytes      txbytes  rhiwat  shiwat          process:pid    state
        tcp4       0      0  127.0.0.1.62009        127.0.0.1.17581        ESTABLISHED            0            0  131072  131072 io.tailscale.ipn:892    00182
        """
        XCTAssertFalse(
            TailscaleProxyPeer.evaluateLoopbackProxy(
                clientPort: clientPort,
                serverPort: serverPort,
                currentUID: myUID,
                pcbLookup: { .restrictedServerEstablished },
                findSameUserPID: { nil },
                isSignedTailscalePID: { _ in false },
                isTrustedPID: { _ in true },
                hasRootDaemon: { true },
                runNetstat: { .output(nonMatchingNetstat) }
            )
        )

        // .notFound must always fail closed.
        XCTAssertFalse(
            TailscaleProxyPeer.evaluateLoopbackProxy(
                clientPort: clientPort,
                serverPort: serverPort,
                currentUID: myUID,
                pcbLookup: { .notFound },
                findSameUserPID: { 4242 },
                isSignedTailscalePID: { _ in true },
                isTrustedPID: { _ in true },
                hasRootDaemon: { true },
                runNetstat: { .unavailable }
            )
        )
    }
}
