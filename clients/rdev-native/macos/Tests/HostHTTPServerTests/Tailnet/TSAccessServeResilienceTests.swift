import Foundation
import XCTest
@testable import TailRemote

final class TSAccessServeResilienceTests: XCTestCase {
    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TSAccessServeResilienceTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let tempDir {
            try? FileManager.default.removeItem(at: tempDir)
        }
    }

    private func makeMockCLI(
        statusJSON: String,
        serveStatusJSON: String,
        logFile: URL,
        statusExitCode: Int32 = 0,
        serveConfigureExitCode: Int32 = 0
    ) throws -> String {
        let statusFile = tempDir.appendingPathComponent("status.json")
        let serveFile = tempDir.appendingPathComponent("serve.json")
        try Data(statusJSON.utf8).write(to: statusFile)
        try Data(serveStatusJSON.utf8).write(to: serveFile)

        let scriptURL = tempDir.appendingPathComponent("mock-tailscale")
        let script = """
        #!/bin/sh
        printf '%s\\n' "$*" >> "\(logFile.path)"
        if [ "$1" = "status" ]; then
            if [ "\(statusExitCode)" -ne 0 ]; then
                echo "daemon unavailable" >&2
                exit \(statusExitCode)
            fi
            cat "\(statusFile.path)"
            exit 0
        fi
        if [ "$1" = "serve" ] && [ "$2" = "status" ]; then
            cat "\(serveFile.path)"
            exit 0
        fi
        if [ "$1" = "serve" ] && [ "$2" = "--bg" ]; then
            if [ "\(serveConfigureExitCode)" -ne 0 ]; then
                echo "serve configure failed" >&2
                exit \(serveConfigureExitCode)
            fi
            exit 0
        fi
        exit 1
        """
        try Data(script.utf8).write(to: scriptURL)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: scriptURL.path)
        return scriptURL.path
    }

    private func statusJSON(
        backendState: String = "Running",
        online: Bool = false,
        dnsName: String = "mac.tail12345.ts.net.",
        certDomains: [String] = []
    ) -> String {
        let certs = certDomains.map { "\"\($0)\"" }.joined(separator: ",")
        return """
        {
          "BackendState": "\(backendState)",
          "TUN": true,
          "Self": {
            "ID": "self-1",
            "DNSName": "\(dnsName)",
            "OS": "macOS",
            "Online": \(online ? "true" : "false"),
            "TailscaleIPs": ["100.64.0.1"]
          },
          "Peer": {
            "peer-key": {
              "ID": "peer-1",
              "DNSName": "iphone.tail12345.ts.net.",
              "OS": "iOS",
              "Online": true,
              "TailscaleIPs": ["100.64.0.2"]
            }
          },
          "CertDomains": [\(certs)]
        }
        """
    }

    private func alreadyConfiguredServeJSON(authority: String = "mac.tail12345.ts.net:7443") -> String {
        """
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "\(authority)": {
              "Handlers": {
                "/": { "Proxy": "http://127.0.0.1:17581" }
              }
            }
          }
        }
        """
    }

    func testConfigureKeepsAlreadyConfiguredServeActiveWhenSelfOffline() throws {
        let logFile = tempDir.appendingPathComponent("calls.log")
        let cli = try makeMockCLI(
            statusJSON: statusJSON(online: false, certDomains: []),
            serveStatusJSON: alreadyConfiguredServeJSON(),
            logFile: logFile
        )

        let access = try TSAccess.configure(cli: cli)
        XCTAssertEqual(access.url.absoluteString, "https://mac.tail12345.ts.net:7443")
        XCTAssertEqual(access.addresses, ["100.64.0.1"])
        XCTAssertEqual(access.peers.count, 1)
        XCTAssertFalse(access.online)

        let calls = try String(contentsOf: logFile, encoding: .utf8)
        XCTAssertFalse(calls.contains("serve --bg"), "Must not invoke serve --bg when already configured")
    }

    func testConfigureRejectsFunnelAndServeConflictEvenWhenSelfOffline() throws {
        let logFile = tempDir.appendingPathComponent("calls.log")
        let funnelJSON = """
        {
          "AllowFunnel": { "mac.tail12345.ts.net:7443": true },
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            }
          }
        }
        """
        let funnelCLI = try makeMockCLI(
            statusJSON: statusJSON(online: false),
            serveStatusJSON: funnelJSON,
            logFile: logFile
        )
        XCTAssertThrowsError(try TSAccess.configure(cli: funnelCLI)) { error in
            XCTAssertFalse(TSAccess.isTransientError(error))
            XCTAssertFalse(TSAccess.preservesRemoteOriginOnError(error))
        }

        let conflictJSON = """
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:9999" } }
            }
          }
        }
        """
        let conflictCLI = try makeMockCLI(
            statusJSON: statusJSON(online: false),
            serveStatusJSON: conflictJSON,
            logFile: logFile
        )
        XCTAssertThrowsError(try TSAccess.configure(cli: conflictCLI)) { error in
            XCTAssertFalse(TSAccess.isTransientError(error))
            XCTAssertFalse(TSAccess.preservesRemoteOriginOnError(error))
        }
    }

    func testConfigureThrowsReconnectingUnconfiguredWhenSelfOfflineAndNeedsConfigure() throws {
        for (name, serveJSON) in [
            ("empty", "{}"),
            ("renamed", alreadyConfiguredServeJSON(authority: "old-mac.tail12345.ts.net:7443"))
        ] {
            let logFile = tempDir.appendingPathComponent("calls-\(name).log")
            let cli = try makeMockCLI(
                statusJSON: statusJSON(online: false, dnsName: "new-mac.tail12345.ts.net."),
                serveStatusJSON: serveJSON,
                logFile: logFile
            )
            XCTAssertThrowsError(try TSAccess.configure(cli: cli), "Case \(name)") { error in
                guard let accessError = error as? TSAccess.AccessError else {
                    return XCTFail("Expected AccessError, got \(error)")
                }
                XCTAssertEqual(accessError, .reconnectingUnconfigured)
                XCTAssertTrue(accessError.isTransient)
                XCTAssertFalse(accessError.preservesRemoteOrigin)
                XCTAssertTrue(AITroubleshoot.isSimpleTailscalePrerequisite(accessError.localizedDescription))
            }
            let calls = try String(contentsOf: logFile, encoding: .utf8)
            XCTAssertFalse(calls.contains("serve --bg"), "Must not invoke serve --bg offline (\(name))")
        }
    }

    func testTransientOutageErrorsPreserveRemoteOrigin() throws {
        let logFile = tempDir.appendingPathComponent("calls-starting.log")
        let startingCLI = try makeMockCLI(
            statusJSON: statusJSON(backendState: "Starting", online: false),
            serveStatusJSON: "{}",
            logFile: logFile
        )
        XCTAssertThrowsError(try TSAccess.configure(cli: startingCLI)) { error in
            XCTAssertTrue(TSAccess.isTransientError(error))
            XCTAssertTrue(TSAccess.preservesRemoteOriginOnError(error))
        }

        let failingCLI = try makeMockCLI(
            statusJSON: "{}",
            serveStatusJSON: "{}",
            logFile: logFile,
            statusExitCode: 1
        )
        XCTAssertThrowsError(try TSAccess.configure(cli: failingCLI)) { error in
            XCTAssertTrue(TSAccess.isTransientError(error))
            XCTAssertTrue(TSAccess.preservesRemoteOriginOnError(error))
        }
    }

    func testConnectWithGraceRetriesOnceOnOfflineAccessOnlyWhenPreviouslyConnected() async throws {
        let url = URL(string: "https://mac.tail12345.ts.net:7443")!

        // Previously connected: offline -> sleep once -> online.
        var attempts = 0
        var sleeps = 0
        let recovered = try await TSAccess.connectWithGrace(
            wasConnected: true,
            graceDelay: .zero,
            connect: {
                attempts += 1
                return TSAccess(url: url, addresses: ["100.64.0.1"], peers: [], online: attempts > 1)
            },
            sleep: { _ in sleeps += 1 }
        )
        XCTAssertEqual(attempts, 2)
        XCTAssertEqual(sleeps, 1)
        XCTAssertTrue(recovered.online)

        // Previously connected: offline -> sleep once -> still offline.
        attempts = 0
        sleeps = 0
        let stillOffline = try await TSAccess.connectWithGrace(
            wasConnected: true,
            graceDelay: .zero,
            connect: {
                attempts += 1
                return TSAccess(url: url, addresses: ["100.64.0.1"], peers: [], online: false)
            },
            sleep: { _ in sleeps += 1 }
        )
        XCTAssertEqual(attempts, 2)
        XCTAssertEqual(sleeps, 1)
        XCTAssertFalse(stillOffline.online)

        // Previously connected: offline -> retry throws transient -> does NOT sleep or attempt a third time.
        attempts = 0
        sleeps = 0
        do {
            _ = try await TSAccess.connectWithGrace(
                wasConnected: true,
                graceDelay: .zero,
                connect: {
                    attempts += 1
                    if attempts == 1 {
                        return TSAccess(url: url, addresses: ["100.64.0.1"], peers: [], online: false)
                    }
                    throw TSAccess.AccessError.reconnecting
                },
                sleep: { _ in sleeps += 1 }
            )
            XCTFail("Expected transient error from second attempt")
        } catch let error as TSAccess.AccessError {
            XCTAssertEqual(error, .reconnecting)
            XCTAssertEqual(attempts, 2)
            XCTAssertEqual(sleeps, 1)
        }

        // Not previously online: returns offline immediately without sleeping.
        attempts = 0
        sleeps = 0
        let immediate = try await TSAccess.connectWithGrace(
            wasConnected: false,
            graceDelay: .zero,
            connect: {
                attempts += 1
                return TSAccess(url: url, addresses: ["100.64.0.1"], peers: [], online: false)
            },
            sleep: { _ in sleeps += 1 }
        )
        XCTAssertEqual(attempts, 1)
        XCTAssertEqual(sleeps, 0)
        XCTAssertFalse(immediate.online)
    }

    func testFailedServeConfigureAfterRemovalOrRenameClearsRemoteOrigin() throws {
        for (name, serveJSON) in [
            ("removed", "{}"),
            ("renamed", alreadyConfiguredServeJSON(authority: "old-mac.tail12345.ts.net:7443"))
        ] {
            let logFile = tempDir.appendingPathComponent("calls-configure-fail-\(name).log")
            let cli = try makeMockCLI(
                statusJSON: statusJSON(
                    online: true,
                    dnsName: "new-mac.tail12345.ts.net.",
                    certDomains: ["new-mac.tail12345.ts.net"]
                ),
                serveStatusJSON: serveJSON,
                logFile: logFile,
                serveConfigureExitCode: 1
            )
            XCTAssertThrowsError(try TSAccess.configure(cli: cli), "Case \(name)") { error in
                XCTAssertTrue(TSAccess.isTransientError(error))
                XCTAssertFalse(
                    TSAccess.preservesRemoteOriginOnError(error),
                    "Failed serve --bg after .needsConfigure (\(name)) must clear stale authority"
                )
            }
        }
    }

    func testConnectWithGracePreservesInvalidationWhenRetryFailsWithPreservingError() async throws {
        let sequences: [(String, TSAccess.AccessError, TSAccess.AccessError)] = [
            (
                "reconnectingUnconfigured -> reconnecting",
                .reconnectingUnconfigured,
                .reconnecting
            ),
            (
                "failed configure -> cli error",
                TSAccess.AccessError("serve configure failed", isTransient: true, preservesRemoteOrigin: false),
                TSAccess.AccessError("daemon unavailable", isTransient: true, preservesRemoteOrigin: true)
            )
        ]

        for (label, firstError, retryError) in sequences {
            var attempts = 0
            var sleeps = 0
            do {
                _ = try await TSAccess.connectWithGrace(
                    wasConnected: true,
                    graceDelay: .zero,
                    connect: {
                        attempts += 1
                        throw attempts == 1 ? firstError : retryError
                    },
                    sleep: { _ in sleeps += 1 }
                )
                XCTFail("Expected error for \(label)")
            } catch let error as TSAccess.AccessError {
                XCTAssertEqual(attempts, 2, label)
                XCTAssertEqual(sleeps, 1, label)
                XCTAssertEqual(error.errorDescription, retryError.errorDescription, label)
                XCTAssertEqual(error.isTransient, retryError.isTransient, label)
                XCTAssertFalse(error.preservesRemoteOrigin, "Must not retain stale authority for \(label)")
            }
        }
    }

    func testDefaultValidateStatusStillThrowsReconnectingWhenSelfOffline() {
        let data = Data(statusJSON(online: false, certDomains: ["mac.tail12345.ts.net"]).utf8)
        XCTAssertThrowsError(try TSAccess.validateStatus(data: data)) { error in
            guard let accessError = error as? TSAccess.AccessError else {
                return XCTFail("Expected AccessError, got \(error)")
            }
            XCTAssertEqual(accessError, .reconnecting)
            XCTAssertTrue(accessError.isTransient)
            XCTAssertTrue(accessError.preservesRemoteOrigin)
        }
    }
}
