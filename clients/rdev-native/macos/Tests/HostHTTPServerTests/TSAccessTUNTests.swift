import AppKit
import Foundation
import XCTest
@testable import TailRemote

final class TSAccessTUNTests: XCTestCase {
    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TSAccessTUNTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let tempDir {
            try? FileManager.default.removeItem(at: tempDir)
        }
    }

    private func statusJSON(
        backendState: String = "Running",
        tunField: String? = "\"TUN\": true",
        online: Bool = true,
        certDomains: [String] = ["mac.tailnet.ts.net"]
    ) -> Data {
        let tunFragment = tunField.map { ", \($0)" } ?? ""
        let certs = certDomains.map { "\"\($0)\"" }.joined(separator: ", ")
        let json = """
        {
          "BackendState": "\(backendState)"\(tunFragment),
          "Self": {
            "ID": "self-1",
            "DNSName": "mac.tailnet.ts.net.",
            "OS": "macOS",
            "Online": \(online ? "true" : "false"),
            "TailscaleIPs": ["100.64.0.1"]
          },
          "CertDomains": [\(certs)],
          "Peer": {}
        }
        """
        return Data(json.utf8)
    }

    private func makeScript(named name: String, body: String) throws -> String {
        let url = tempDir.appendingPathComponent(name)
        try Data(body.utf8).write(to: url)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: url.path)
        return url.path
    }

    func testValidateStatusRejectsUserspaceModeTUNFalse() {
        XCTAssertThrowsError(try TSAccess.validateStatus(data: statusJSON(tunField: "\"TUN\": false"))) { error in
            let accessError = error as? TSAccess.AccessError
            XCTAssertEqual(accessError, .tunRequired)
            XCTAssertEqual(accessError?.isTransient, false)
            XCTAssertTrue(error.localizedDescription.contains("TUN=false"))
            XCTAssertFalse(AITroubleshoot.isSimpleTailscalePrerequisite(error.localizedDescription))
        }
    }

    func testValidateStatusAcceptsTUNTrueAndOmittedOrNullTUN() throws {
        for tunField in ["\"TUN\": true", nil, "\"TUN\": null"] {
            let validated = try TSAccess.validateStatus(data: statusJSON(tunField: tunField))
            XCTAssertEqual(validated.url.absoluteString, "https://mac.tailnet.ts.net:\(TSAccess.remotePort)")
            XCTAssertEqual(validated.addresses, ["100.64.0.1"])
        }
    }

    func testValidateStatusOrderingPrecedenceWithTUNFalse() {
        XCTAssertThrowsError(try TSAccess.validateStatus(data: statusJSON(backendState: "Starting", tunField: "\"TUN\": false"))) { error in
            XCTAssertEqual(error as? TSAccess.AccessError, .reconnecting)
            XCTAssertTrue(TSAccess.isTransientError(error))
        }

        XCTAssertThrowsError(try TSAccess.validateStatus(data: statusJSON(backendState: "Stopped", tunField: "\"TUN\": false"))) { error in
            XCTAssertEqual(error.localizedDescription, "Connect to Tailscale.")
            XCTAssertFalse(TSAccess.isTransientError(error))
        }

        XCTAssertThrowsError(try TSAccess.validateStatus(data: statusJSON(tunField: "\"TUN\": false", online: false, certDomains: []))) { error in
            XCTAssertEqual(error as? TSAccess.AccessError, .tunRequired)
        }
    }

    func testConnectWithGraceDoesNotRetryTUNRequired() async {
        var attempts = 0
        var sleeps = 0

        do {
            _ = try await TSAccess.connectWithGrace(
                wasConnected: true,
                connect: {
                    attempts += 1
                    throw TSAccess.AccessError.tunRequired
                },
                sleep: { _ in
                    sleeps += 1
                }
            )
            XCTFail("Expected tunRequired error")
        } catch {
            XCTAssertEqual(error as? TSAccess.AccessError, .tunRequired)
        }

        XCTAssertEqual(attempts, 1)
        XCTAssertEqual(sleeps, 0)
    }

    func testConfigureAbortsBeforeServeWhenTUNFalseAndSucceedsWhenTUNTrue() throws {
        let logURL = tempDir.appendingPathComponent("calls.log")
        let statusFalse = String(decoding: statusJSON(tunField: "\"TUN\": false"), as: UTF8.self)
        let cliFalse = try makeScript(
            named: "ts-false",
            body: """
            #!/bin/sh
            echo "$@" >> "\(logURL.path)"
            if [ "$1" = "status" ]; then
              cat <<'EOF'
            \(statusFalse)
            EOF
              exit 0
            fi
            exit 1
            """
        )

        XCTAssertThrowsError(try TSAccess.configure(cli: cliFalse)) { error in
            XCTAssertEqual(error as? TSAccess.AccessError, .tunRequired)
        }
        let loggedCalls = try String(contentsOf: logURL, encoding: .utf8)
        XCTAssertEqual(loggedCalls.trimmingCharacters(in: .whitespacesAndNewlines), "status --json")

        let statusTrue = String(decoding: statusJSON(tunField: "\"TUN\": true"), as: UTF8.self)
        let serveJSON = """
        {
          "TCP": { "\(TSAccess.remotePort)": { "HTTPS": true } },
          "Web": {
            "mac.tailnet.ts.net:\(TSAccess.remotePort)": {
              "Handlers": { "/": { "Proxy": "\(TSAccess.localURL.absoluteString)" } }
            }
          }
        }
        """
        let cliTrue = try makeScript(
            named: "ts-true",
            body: """
            #!/bin/sh
            if [ "$1" = "status" ]; then
              cat <<'EOF'
            \(statusTrue)
            EOF
              exit 0
            fi
            if [ "$1" = "serve" ] && [ "$2" = "status" ]; then
              cat <<'EOF'
            \(serveJSON)
            EOF
              exit 0
            fi
            exit 1
            """
        )

        let access = try TSAccess.configure(cli: cliTrue)
        XCTAssertEqual(access.url.absoluteString, "https://mac.tailnet.ts.net:\(TSAccess.remotePort)")
    }

    @MainActor
    func testHubUIShowsConciseTUNErrorWithCopyForAIAndPreservesDirectNetworkReady() {
        _ = NSApplication.shared
        let model = HubViewModel(
            host: HostController(),
            onSyncTailnet: { $0() },
            onOpenPeer: { _ in },
            onPeersUpdated: { _ in },
            readRecent: { [:] }
        )
        let vc = HubViewController(model: model)
        _ = vc.view

        let tunError = TSAccess.AccessError.tunRequired.errorDescription
        let lang = AppLanguage.shared
        let expectedSubtitle = lang.t("tailscale.tunRequired")

        func makeState(directEnabled: Bool) -> HubState {
            HubState(
                languageCode: "en",
                deviceName: "Test Mac",
                remoteURL: nil,
                networkError: tunError,
                displayError: nil,
                screenRecording: true,
                accessibility: true,
                launchAtLogin: false,
                lockScreenAccess: false,
                connections: 0,
                peers: [],
                incomingPeerIDs: [],
                connectingPeerIDs: [],
                wakingPeerIDs: [],
                peerWakeFeedback: [:],
                copiedPeerID: nil,
                discovering: false,
                discoveryError: tunError,
                copied: false,
                directEnabled: directEnabled,
                directPort: 7444,
                directToken: directEnabled ? "tok123" : "",
                directInterfaces: [],
                selectedDirectAddress: "",
                directError: nil,
                directCopied: false,
                shareTab: .tailscale,
                aiCopiedTarget: nil,
                updaterState: .idle,
                appVersion: "2.1.0"
            )
        }

        func visibleLabels(in view: NSView) -> [String] {
            if view.isHidden { return [] }
            var out: [String] = []
            if let tf = view as? NSTextField, !tf.stringValue.isEmpty {
                out.append(tf.stringValue)
            }
            for child in view.subviews {
                out.append(contentsOf: visibleLabels(in: child))
            }
            return out
        }

        vc.render(makeState(directEnabled: false), force: true)
        XCTAssertEqual(vc.statusLabel.stringValue, lang.t("status.offline"))
        let tsLabels = visibleLabels(in: vc.tailscaleCard.view)
        XCTAssertTrue(tsLabels.contains(expectedSubtitle))
        XCTAssertTrue(tsLabels.contains(lang.t("ai.copy")))
        XCTAssertFalse(tsLabels.contains(lang.t("share.copyLink")))
        XCTAssertTrue(visibleLabels(in: vc.emptyCard).contains(expectedSubtitle))

        vc.render(makeState(directEnabled: true), force: true)
        XCTAssertEqual(vc.statusLabel.stringValue, lang.t("status.ready"))
    }
}
