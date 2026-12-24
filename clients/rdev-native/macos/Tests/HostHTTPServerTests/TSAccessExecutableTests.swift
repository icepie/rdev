import Foundation
import XCTest
@testable import TailRemote

final class TSAccessExecutableTests: XCTestCase {
    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TSAccessExecutableTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        TSAccess.invalidateCachedExecutable()
        if let tempDir {
            try? FileManager.default.removeItem(at: tempDir)
        }
    }

    func testDefaultCandidatePathsIncludesLocalizedAppStoreBundleInOrder() {
        XCTAssertEqual(TSAccess.defaultCandidatePaths, [
            "/Applications/Tailscale.app/Contents/MacOS/Tailscale",
            "/Applications/Tailscale.localized/Tailscale.app/Contents/MacOS/Tailscale",
            "/opt/homebrew/bin/tailscale",
            "/usr/local/bin/tailscale"
        ])
    }

    func testResolveExecutableFindsLocalizedBundleWhenSoleCandidate() throws {
        let localizedExecutable = tempDir
            .appendingPathComponent("Applications/Tailscale.localized/Tailscale.app/Contents/MacOS/Tailscale")
        try FileManager.default.createDirectory(
            at: localizedExecutable.deletingLastPathComponent(),
            withIntermediateDirectories: true
        )

        let script = """
        #!/bin/sh
        if [ "$1" = "--version" ]; then
            echo "1.106.4"
            exit 0
        fi
        if [ "$1" = "status" ] && [ "$2" = "--json" ]; then
            cat <<'JSON'
        {"BackendState":"Running","TUN":true,"Self":{"ID":"self-1","HostName":"mac","DNSName":"mac.tailnet.ts.net.","OS":"macOS","TailscaleIPs":["100.64.0.1"],"Online":true},"CertDomains":["mac.tailnet.ts.net"],"Peer":{}}
        JSON
            exit 0
        fi
        if [ "$1" = "serve" ] && [ "$2" = "status" ] && [ "$3" = "--json" ]; then
            cat <<'JSON'
        {"TCP":{"\(TSAccess.remotePort)":{"HTTPS":true}},"Web":{"mac.tailnet.ts.net:\(TSAccess.remotePort)":{"Handlers":{"/":{"Proxy":"\(TSAccess.localURL.absoluteString)"}}}}}
        JSON
            exit 0
        fi
        exit 1
        """
        try Data(script.utf8).write(to: localizedExecutable)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: localizedExecutable.path)

        let candidates = [
            tempDir.appendingPathComponent("Applications/Tailscale.app/Contents/MacOS/Tailscale").path,
            localizedExecutable.path,
            tempDir.appendingPathComponent("opt/homebrew/bin/tailscale").path,
            tempDir.appendingPathComponent("usr/local/bin/tailscale").path
        ]

        let resolved = try TSAccess.resolveExecutable(candidates: candidates)
        XCTAssertEqual(resolved, localizedExecutable.path)

        let access = try TSAccess.configure(cli: resolved)
        XCTAssertEqual(access.url.absoluteString, "https://mac.tailnet.ts.net:\(TSAccess.remotePort)")
        XCTAssertEqual(access.addresses, ["100.64.0.1"])
    }

    func testCachedExecutableReusesResolvedPathAndInvalidatesOnFailure() throws {
        let probeLog = tempDir.appendingPathComponent("probes.log")
        let failFlag = tempDir.appendingPathComponent("fail-first")
        let first = tempDir.appendingPathComponent("tailscale-first")
        let second = tempDir.appendingPathComponent("tailscale-second")

        let firstScript = """
        #!/bin/sh
        if [ "$1" = "--version" ]; then
            echo "first" >> "\(probeLog.path)"
            if [ -f "\(failFlag.path)" ]; then
                exit 1
            fi
            echo "1.106.4"
            exit 0
        fi
        if [ -f "\(failFlag.path)" ]; then
            exit 1
        fi
        exit 0
        """
        let secondScript = """
        #!/bin/sh
        if [ "$1" = "--version" ]; then
            echo "second" >> "\(probeLog.path)"
            echo "1.106.4"
            exit 0
        fi
        exit 0
        """
        try Data(firstScript.utf8).write(to: first)
        try Data(secondScript.utf8).write(to: second)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: first.path)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: second.path)

        let candidates = [first.path, second.path]
        TSAccess.invalidateCachedExecutable()

        let resolved1 = try TSAccess.cachedExecutable(candidates: candidates)
        let resolved2 = try TSAccess.cachedExecutable(candidates: candidates)
        XCTAssertEqual(resolved1, first.path)
        XCTAssertEqual(resolved2, first.path)
        let probesBeforeFailure = try String(contentsOf: probeLog, encoding: .utf8)
            .split(separator: "\n")
        XCTAssertEqual(probesBeforeFailure.count, 1)

        try Data("1".utf8).write(to: failFlag)
        XCTAssertThrowsError(try TSAccess.configure(cli: first.path))

        let resolvedAfterFailure = try TSAccess.cachedExecutable(candidates: candidates)
        XCTAssertEqual(resolvedAfterFailure, second.path)
    }

    func testResolveExecutableRejectsGroupAndWorldWritableBinariesAndDirs() throws {
        let script = "#!/bin/sh\necho 1.106.4\n"

        let groupWritable = tempDir.appendingPathComponent("tailscale-gw")
        try Data(script.utf8).write(to: groupWritable)
        try FileManager.default.setAttributes([.posixPermissions: 0o775], ofItemAtPath: groupWritable.path)
        XCTAssertFalse(TSAccess.isTrustedExecutable(at: groupWritable.path))

        let worldWritable = tempDir.appendingPathComponent("tailscale-ww")
        try Data(script.utf8).write(to: worldWritable)
        try FileManager.default.setAttributes([.posixPermissions: 0o777], ofItemAtPath: worldWritable.path)
        XCTAssertFalse(TSAccess.isTrustedExecutable(at: worldWritable.path))

        let badDir = tempDir.appendingPathComponent("world-writable-dir", isDirectory: true)
        try FileManager.default.createDirectory(at: badDir, withIntermediateDirectories: true)
        let inBadDir = badDir.appendingPathComponent("tailscale")
        try Data(script.utf8).write(to: inBadDir)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: inBadDir.path)
        try FileManager.default.setAttributes([.posixPermissions: 0o777], ofItemAtPath: badDir.path)
        XCTAssertFalse(TSAccess.isTrustedExecutable(at: inBadDir.path))

        let good = tempDir.appendingPathComponent("tailscale-ok")
        try Data(script.utf8).write(to: good)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: good.path)

        let resolved = try TSAccess.resolveExecutable(candidates: [groupWritable.path, worldWritable.path, inBadDir.path, good.path])
        XCTAssertEqual(resolved, good.path)
    }
}
