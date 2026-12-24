import Foundation
import XCTest
@testable import TailRemote

final class TSAccessTests: XCTestCase {
    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TSAccessTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let tempDir {
            try? FileManager.default.removeItem(at: tempDir)
        }
    }

    private func makeScript(named name: String, body: String) throws -> String {
        let url = tempDir.appendingPathComponent(name)
        try Data(body.utf8).write(to: url)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: url.path)
        return url.path
    }

    func testResolveExecutableSkipsStaleWrapperAndBrokenSymlink() throws {
        let missingTarget = tempDir.appendingPathComponent("missing/Tailscale").path
        let staleWrapper = try makeScript(
            named: "stale-tailscale",
            body: "#!/bin/sh\n\"\(missingTarget)\" \"$@\"\n"
        )
        let brokenSymlink = tempDir.appendingPathComponent("broken-link").path
        try FileManager.default.createSymbolicLink(atPath: brokenSymlink, withDestinationPath: missingTarget)

        let exit126Wrapper = try makeScript(
            named: "denied-tailscale",
            body: "#!/bin/sh\nexit 126\n"
        )
        let workingCLI = try makeScript(
            named: "working-tailscale",
            body: "#!/bin/sh\necho '1.98.1'\nexit 0\n"
        )

        let resolved = try TSAccess.resolveExecutable(candidates: [
            staleWrapper,
            brokenSymlink,
            exit126Wrapper,
            workingCLI
        ])
        XCTAssertEqual(resolved, workingCLI)
    }

    func testResolveExecutableThrowsInstallMessageWhenOnlyStaleWrapperExists() throws {
        let missingTarget = tempDir.appendingPathComponent("missing/Tailscale").path
        let staleWrapper = try makeScript(
            named: "stale-tailscale",
            body: "#!/bin/sh\n\"\(missingTarget)\" \"$@\"\n"
        )

        XCTAssertThrowsError(try TSAccess.resolveExecutable(candidates: [staleWrapper])) { error in
            XCTAssertEqual(error.localizedDescription, "Connect Tailscale to continue.")
            XCTAssertTrue(AITroubleshoot.isSimpleTailscalePrerequisite(error.localizedDescription))
        }
    }

    func testAITroubleshootPromptFormatAndRedaction() {
        let zhPrompt = AITroubleshoot.buildPrompt(
            context: "Direct Network",
            error: "bind failed for http://192.168.1.2:7444/?token=secret123&foo=bar",
            status: "token=anotherSecret port=7444",
            langCode: "zh-Hans",
            platform: "macOS 15.4.0 (arm64)",
            version: "1.2.3"
        )
        XCTAssertTrue(zhPrompt.hasPrefix("参考 https://tailremote.com/SKILL.md 排查以下问题："))
        XCTAssertTrue(zhPrompt.contains("平台: macOS 15.4.0 (arm64)"))
        XCTAssertTrue(zhPrompt.contains("版本: 1.2.3"))
        XCTAssertTrue(zhPrompt.contains("token=<redacted>&foo=bar"))
        XCTAssertTrue(zhPrompt.contains("token=<redacted> port=7444"))
        XCTAssertFalse(zhPrompt.contains("secret123"))
        XCTAssertFalse(zhPrompt.contains("anotherSecret"))

        let enPrompt = AITroubleshoot.buildPrompt(
            context: "Tailscale host setup",
            error: "exit code 127",
            status: "offline",
            langCode: "en",
            platform: "macOS 15.4.0 (arm64)",
            version: "1.2.3"
        )
        XCTAssertTrue(enPrompt.hasPrefix("Troubleshoot this issue using https://tailremote.com/SKILL.md:"))
        XCTAssertTrue(enPrompt.contains("Platform: macOS 15.4.0 (arm64)"))
        XCTAssertTrue(enPrompt.contains("Version: 1.2.3"))
        XCTAssertTrue(enPrompt.contains("Error: exit code 127"))
    }

    func testValidateStatusOfflineSelfWithValidIPAndDNSThrowsReconnecting() throws {
        let json = """
        {
          "BackendState": "Running",
          "Self": {
            "ID": "self-1",
            "DNSName": "mac.tail12345.ts.net.",
            "OS": "macOS",
            "Online": false,
            "TailscaleIPs": ["100.64.0.1"]
          },
          "CertDomains": ["mac.tail12345.ts.net"]
        }
        """
        XCTAssertThrowsError(try TSAccess.validateStatus(data: Data(json.utf8))) { error in
            guard let accessError = error as? TSAccess.AccessError else {
                return XCTFail("Expected TSAccess.AccessError, got \(error)")
            }
            XCTAssertEqual(accessError, .reconnecting)
            XCTAssertTrue(accessError.isTransient)
            XCTAssertEqual(accessError.localizedDescription, "Tailscale is reconnecting...")
            XCTAssertFalse(accessError.localizedDescription.contains("A Tailscale address and DNS name are required for HTTPS."))
            XCTAssertTrue(AITroubleshoot.isSimpleTailscalePrerequisite(accessError.localizedDescription))
        }
    }

    func testValidateStatusMissingIPOrDNSThrowsHTTPSConfigError() throws {
        let missingIP = """
        {
          "BackendState": "Running",
          "Self": {
            "ID": "self-1",
            "DNSName": "mac.tail12345.ts.net.",
            "OS": "macOS",
            "Online": true,
            "TailscaleIPs": []
          },
          "CertDomains": ["mac.tail12345.ts.net"]
        }
        """
        XCTAssertThrowsError(try TSAccess.validateStatus(data: Data(missingIP.utf8))) { error in
            XCTAssertEqual(error.localizedDescription, "A Tailscale address and DNS name are required for HTTPS.")
            XCTAssertFalse(TSAccess.isTransientError(error))
        }

        let missingDNS = """
        {
          "BackendState": "Running",
          "Self": {
            "ID": "self-1",
            "DNSName": "",
            "OS": "macOS",
            "Online": true,
            "TailscaleIPs": ["100.64.0.1"]
          },
          "CertDomains": ["mac.tail12345.ts.net"]
        }
        """
        XCTAssertThrowsError(try TSAccess.validateStatus(data: Data(missingDNS.utf8))) { error in
            XCTAssertEqual(error.localizedDescription, "A Tailscale address and DNS name are required for HTTPS.")
            XCTAssertFalse(TSAccess.isTransientError(error))
        }
    }

    func testValidateStatusStartingBackendIsTransientReconnecting() throws {
        let starting = #"{"BackendState":"Starting"}"#
        XCTAssertThrowsError(try TSAccess.validateStatus(data: Data(starting.utf8))) { error in
            XCTAssertEqual(error as? TSAccess.AccessError, .reconnecting)
            XCTAssertTrue(TSAccess.isTransientError(error))
        }

        let stopped = #"{"BackendState":"Stopped"}"#
        XCTAssertThrowsError(try TSAccess.validateStatus(data: Data(stopped.utf8))) { error in
            XCTAssertEqual(error.localizedDescription, "Connect to Tailscale.")
            XCTAssertFalse(TSAccess.isTransientError(error))
        }
    }

    func testConnectWithGraceRecoversSilentlyOnSingleTransientFailureWhileConnected() async throws {
        let expected = TSAccess(
            url: URL(string: "https://mac.tail12345.ts.net:7443")!,
            addresses: ["100.64.0.1"],
            peers: []
        )
        var attempts = 0
        var sleeps: [Duration] = []

        let result = try await TSAccess.connectWithGrace(
            wasConnected: true,
            graceDelay: .milliseconds(5),
            connect: {
                attempts += 1
                if attempts == 1 {
                    throw TSAccess.AccessError.reconnecting
                }
                return expected
            },
            sleep: { duration in
                sleeps.append(duration)
            }
        )

        XCTAssertEqual(attempts, 2)
        XCTAssertEqual(sleeps, [.milliseconds(5)])
        XCTAssertEqual(result.url, expected.url)
        XCTAssertEqual(result.addresses, expected.addresses)
    }

    func testConnectWithGraceSurfacesErrorOnConsecutiveTransientFailures() async {
        var attempts = 0
        var sleeps: [Duration] = []

        do {
            _ = try await TSAccess.connectWithGrace(
                wasConnected: true,
                graceDelay: .milliseconds(5),
                connect: {
                    attempts += 1
                    throw TSAccess.AccessError.reconnecting
                },
                sleep: { duration in
                    sleeps.append(duration)
                }
            )
            XCTFail("Expected consecutive transient failures to throw")
        } catch {
            XCTAssertEqual(attempts, 2)
            XCTAssertEqual(sleeps, [.milliseconds(5)])
            XCTAssertEqual(error as? TSAccess.AccessError, .reconnecting)
        }
    }

    func testConnectWithGraceDoesNotRetryWhenDisconnectedOrNonTransient() async {
        var disconnectedAttempts = 0
        var disconnectedSleeps = 0
        do {
            _ = try await TSAccess.connectWithGrace(
                wasConnected: false,
                graceDelay: .milliseconds(5),
                connect: {
                    disconnectedAttempts += 1
                    throw TSAccess.AccessError.reconnecting
                },
                sleep: { _ in disconnectedSleeps += 1 }
            )
            XCTFail("Expected error when not previously connected")
        } catch {
            XCTAssertEqual(disconnectedAttempts, 1)
            XCTAssertEqual(disconnectedSleeps, 0)
            XCTAssertEqual(error as? TSAccess.AccessError, .reconnecting)
        }

        var nonTransientAttempts = 0
        var nonTransientSleeps = 0
        do {
            _ = try await TSAccess.connectWithGrace(
                wasConnected: true,
                graceDelay: .milliseconds(5),
                connect: {
                    nonTransientAttempts += 1
                    throw TSAccess.AccessError("Connect to Tailscale.")
                },
                sleep: { _ in nonTransientSleeps += 1 }
            )
            XCTFail("Expected non-transient error to throw immediately")
        } catch {
            XCTAssertEqual(nonTransientAttempts, 1)
            XCTAssertEqual(nonTransientSleeps, 0)
            XCTAssertEqual(error.localizedDescription, "Connect to Tailscale.")
        }
    }

    @MainActor
    func testRefreshPeersBackgroundSkipsSyncInDirectOnlyMode() async {
        let host = HostController()
        host.access = nil
        host.networkError = "Connect Tailscale to continue."
        var syncCalls = 0
        var observingDiscovering: [Bool] = []

        let model = HubViewModel(
            host: host,
            onSyncTailnet: { done in syncCalls += 1; done() },
            onOpenPeer: { _ in },
            onPeersUpdated: { _ in },
            readRecent: { [:] }
        )
        model.directEnabled = true
        model.discoveryError = "Connect Tailscale to continue."
        model.onChange = { state in
            observingDiscovering.append(state.discovering)
        }

        await withCheckedContinuation { cont in
            model.refreshPeers(background: true) { cont.resume() }
        }

        XCTAssertEqual(syncCalls, 0)
        XCTAssertFalse(model.discovering)
        XCTAssertTrue(observingDiscovering.isEmpty)
        XCTAssertEqual(model.discoveryError, "Connect Tailscale to continue.")
    }

    @MainActor
    func testRefreshPeersBackgroundPreservesDiscoveryErrorWithoutFlicker() async {
        let host = HostController()
        host.access = nil
        host.networkError = "Connect Tailscale to continue."
        var syncCalls = 0
        var changeCount = 0
        var sawDiscoveringTrue = false
        var sawNilErrorDuringSync = false

        var modelRef: HubViewModel?
        let model = HubViewModel(
            host: host,
            onSyncTailnet: { done in
                syncCalls += 1
                if modelRef?.discovering == true { sawDiscoveringTrue = true }
                if modelRef?.discoveryError == nil { sawNilErrorDuringSync = true }
                done()
            },
            onOpenPeer: { _ in },
            onPeersUpdated: { _ in },
            readRecent: { [:] }
        )
        modelRef = model
        model.directEnabled = false
        model.discoveryError = "Connect Tailscale to continue."
        model.onChange = { state in
            changeCount += 1
            if state.discovering { sawDiscoveringTrue = true }
        }

        await withCheckedContinuation { cont in
            model.refreshPeers(background: true) { cont.resume() }
        }

        XCTAssertEqual(syncCalls, 1)
        XCTAssertFalse(sawDiscoveringTrue)
        XCTAssertFalse(sawNilErrorDuringSync)
        XCTAssertFalse(model.discovering)
        XCTAssertEqual(model.discoveryError, "Connect Tailscale to continue.")
        XCTAssertEqual(changeCount, 0)
    }

    @MainActor
    func testRefreshPeersManualStillSyncsInDirectOnlyMode() async {
        let host = HostController()
        host.access = nil
        host.networkError = "Connect Tailscale to continue."
        var syncCalls = 0
        var sawDiscoveringTrue = false

        var modelRef: HubViewModel?
        let model = HubViewModel(
            host: host,
            onSyncTailnet: { done in
                syncCalls += 1
                if modelRef?.discovering == true { sawDiscoveringTrue = true }
                done()
            },
            onOpenPeer: { _ in },
            onPeersUpdated: { _ in },
            readRecent: { [:] }
        )
        modelRef = model
        model.directEnabled = true

        await withCheckedContinuation { cont in
            model.refreshPeers(background: false) { cont.resume() }
        }

        XCTAssertEqual(syncCalls, 1)
        XCTAssertTrue(sawDiscoveringTrue)
        XCTAssertFalse(model.discovering)
        XCTAssertEqual(model.discoveryError, "Connect Tailscale to continue.")
    }

    @MainActor
    func testTailnetRecoveryRetriesFastThenSlowAndStopsWhenConnected() async {
        var sleeps: [Duration] = []
        var attempts = 0
        let done = expectation(description: "recovery connected")

        let controller = TailnetRecoveryController(
            wakeDelay: .milliseconds(2),
            networkDebounceDelay: .milliseconds(1),
            fastRetryInterval: .milliseconds(5),
            fastRetryCount: 3,
            slowRetryInterval: .milliseconds(30),
            sync: {
                attempts += 1
                if attempts == 5 {
                    done.fulfill()
                    return true
                }
                return false
            },
            sleep: { duration in
                sleeps.append(duration)
                await Task.yield()
            }
        )

        controller.updateConnectionState(connected: false)
        // Duplicate disconnected notification while loop is running must not spawn a second loop.
        controller.updateConnectionState(connected: false)
        XCTAssertTrue(controller.isRecovering)

        await fulfillment(of: [done], timeout: 2.0)
        await Task.yield()

        XCTAssertFalse(controller.isRecovering)
        XCTAssertEqual(attempts, 5)
        XCTAssertEqual(sleeps, [
            .milliseconds(5),
            .milliseconds(5),
            .milliseconds(5),
            .milliseconds(30),
            .milliseconds(30)
        ])
    }

    @MainActor
    func testTailnetRecoveryWakeDelaysThenRetriesUntilConnected() async {
        var sleeps: [Duration] = []
        var attempts = 0
        let done = expectation(description: "wake recovery connected")

        let controller = TailnetRecoveryController(
            wakeDelay: .milliseconds(2),
            networkDebounceDelay: .milliseconds(1),
            fastRetryInterval: .milliseconds(5),
            fastRetryCount: 2,
            slowRetryInterval: .milliseconds(30),
            sync: {
                attempts += 1
                if attempts == 2 {
                    done.fulfill()
                    return true
                }
                return false
            },
            sleep: { duration in
                sleeps.append(duration)
                await Task.yield()
            }
        )

        controller.handleWake()
        await fulfillment(of: [done], timeout: 2.0)
        await Task.yield()

        XCTAssertFalse(controller.isRecovering)
        XCTAssertEqual(attempts, 2)
        XCTAssertEqual(sleeps, [.milliseconds(2), .milliseconds(5)])
    }

    @MainActor
    func testTailnetRecoveryNetworkSatisfiedRespectsConnectionState() async {
        var sleeps: [Duration] = []
        var attempts = 0
        let done = expectation(description: "network recovery connected")

        let controller = TailnetRecoveryController(
            wakeDelay: .milliseconds(2),
            networkDebounceDelay: .milliseconds(1),
            fastRetryInterval: .milliseconds(5),
            fastRetryCount: 2,
            slowRetryInterval: .milliseconds(30),
            sync: {
                attempts += 1
                done.fulfill()
                return true
            },
            sleep: { duration in
                sleeps.append(duration)
                await Task.yield()
            }
        )

        controller.handleNetworkSatisfied(isConnected: true)
        XCTAssertFalse(controller.isRecovering)
        XCTAssertEqual(attempts, 0)

        controller.handleNetworkSatisfied(isConnected: false)
        await fulfillment(of: [done], timeout: 2.0)
        await Task.yield()

        XCTAssertFalse(controller.isRecovering)
        XCTAssertEqual(attempts, 1)
        XCTAssertEqual(sleeps, [.milliseconds(1)])
    }

    @MainActor
    func testTailnetRecoveryStopCancelsAndPreventsRearm() async {
        var attempts = 0
        let enteredSleep = expectation(description: "entered sleep")
        let cancelled = expectation(description: "sleep cancelled")

        let controller = TailnetRecoveryController(
            wakeDelay: .milliseconds(2),
            networkDebounceDelay: .milliseconds(1),
            fastRetryInterval: .seconds(60),
            fastRetryCount: 2,
            slowRetryInterval: .seconds(60),
            sync: {
                attempts += 1
                return false
            },
            sleep: { duration in
                enteredSleep.fulfill()
                do {
                    try await Task.sleep(for: duration)
                } catch {
                    cancelled.fulfill()
                    throw error
                }
            }
        )

        controller.updateConnectionState(connected: false)
        await fulfillment(of: [enteredSleep], timeout: 2.0)
        XCTAssertTrue(controller.isRecovering)

        controller.stop()
        await fulfillment(of: [cancelled], timeout: 2.0)
        XCTAssertFalse(controller.isRecovering)

        controller.handleWake()
        controller.updateConnectionState(connected: false)
        controller.handleNetworkSatisfied(isConnected: false)
        XCTAssertFalse(controller.isRecovering)
        XCTAssertEqual(attempts, 0)
    }

    @MainActor
    func testTailnetRecoveryPreWakeSyncDoesNotCancelPendingWakeCheck() async {
        var attempts = 0
        let wakeSleepEntered = expectation(description: "wake sleep entered")
        let wakeSyncDone = expectation(description: "wake sync completed")
        var resumeWakeSleep: CheckedContinuation<Void, Error>?

        let controller = TailnetRecoveryController(
            wakeDelay: .seconds(2),
            networkDebounceDelay: .milliseconds(1),
            fastRetryInterval: .milliseconds(1),
            fastRetryCount: 2,
            slowRetryInterval: .milliseconds(5),
            sync: {
                attempts += 1
                wakeSyncDone.fulfill()
                return true
            },
            sleep: { _ in
                wakeSleepEntered.fulfill()
                try await withCheckedThrowingContinuation { cont in
                    resumeWakeSleep = cont
                }
            }
        )

        let preWakeGeneration = controller.currentGeneration
        controller.handleWake()
        await fulfillment(of: [wakeSleepEntered], timeout: 2.0)
        XCTAssertTrue(controller.isRecovering)

        // An older sync started before handleWake() finishes with connected=true:
        // it must not cancel the pending post-wake check.
        controller.updateConnectionState(connected: true, generation: preWakeGeneration)
        XCTAssertTrue(controller.isRecovering)
        XCTAssertEqual(attempts, 0)

        resumeWakeSleep?.resume()
        await fulfillment(of: [wakeSyncDone], timeout: 2.0)
        XCTAssertEqual(attempts, 1)
    }

    @MainActor
    func testTailnetRecoveryWakeRunsFreshSyncAfterPreWakeSyncCompletes() async {
        var attempts = 0
        let firstSyncStarted = expectation(description: "first sync started")
        let secondSyncDone = expectation(description: "fresh post-wake sync ran")
        var releaseFirstSync: CheckedContinuation<Void, Never>?

        let controller = TailnetRecoveryController(
            wakeDelay: .milliseconds(1),
            networkDebounceDelay: .milliseconds(1),
            fastRetryInterval: .milliseconds(1),
            fastRetryCount: 2,
            slowRetryInterval: .milliseconds(5),
            sync: {
                attempts += 1
                if attempts == 1 {
                    firstSyncStarted.fulfill()
                    await withCheckedContinuation { cont in
                        releaseFirstSync = cont
                    }
                    return true
                }
                secondSyncDone.fulfill()
                return true
            },
            sleep: { _ in }
        )

        let preWakeTask = Task { @MainActor in
            await controller.performSync()
        }
        await fulfillment(of: [firstSyncStarted], timeout: 2.0)

        // Wake fires while the pre-wake sync is still in flight; wake delay finishes before pre-wake sync returns.
        controller.handleWake()
        await Task.yield()

        releaseFirstSync?.resume()
        _ = await preWakeTask.value
        await fulfillment(of: [secondSyncDone], timeout: 2.0)
        XCTAssertEqual(attempts, 2)
    }

    private func decodeServeJSON(_ json: String) throws -> [String: Any] {
        try JSONObject.decode(Data(json.utf8))
    }

    private func assertServeConflict(_ json: String, authority: String = "new-mac.tail12345.ts.net:7443", file: StaticString = #filePath, line: UInt = #line) throws {
        let config = try decodeServeJSON(json)
        XCTAssertThrowsError(try TSAccess.evaluateServeConfig(config, authority: authority), file: file, line: line) { error in
            XCTAssertEqual(
                error.localizedDescription,
                "Tailscale port 7443 already serves a different application.",
                file: file,
                line: line
            )
        }
    }

    func testEvaluateServeConfigAcceptsCurrentAndStaleOwnMappings() throws {
        let authority = "new-mac.tail12345.ts.net:7443"

        let empty = try decodeServeJSON("{}")
        XCTAssertEqual(try TSAccess.evaluateServeConfig(empty, authority: authority), .needsConfigure)

        let current127 = try decodeServeJSON("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "new-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            },
            "new-mac.tail12345.ts.net:443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:8080" } }
            }
          }
        }
        """)
        XCTAssertEqual(try TSAccess.evaluateServeConfig(current127, authority: authority), .alreadyConfigured)

        let currentLocalhost = try decodeServeJSON("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "new-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://localhost:17581" } }
            }
          }
        }
        """)
        XCTAssertEqual(try TSAccess.evaluateServeConfig(currentLocalhost, authority: authority), .alreadyConfigured)

        let renamedStaleOnly = try decodeServeJSON("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "old-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            }
          }
        }
        """)
        XCTAssertEqual(try TSAccess.evaluateServeConfig(renamedStaleOnly, authority: authority), .needsConfigure)

        let currentAndStale = try decodeServeJSON("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "old-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            },
            "new-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            }
          }
        }
        """)
        XCTAssertEqual(try TSAccess.evaluateServeConfig(currentAndStale, authority: authority), .alreadyConfigured)
    }

    func testEvaluateServeConfigRejectsForeignMixedAndRawTCPConflicts() throws {
        try assertServeConflict("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "old-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:8080" } }
            }
          }
        }
        """)

        try assertServeConflict("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "old-mac.tail12345.ts.net:7443": {
              "Handlers": {
                "/": { "Proxy": "http://127.0.0.1:17581" },
                "/api": { "Proxy": "http://127.0.0.1:9000" }
              }
            }
          }
        }
        """)

        try assertServeConflict("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "old-mac.tail12345.ts.net:7443": {
              "Handlers": { "/app": { "Proxy": "http://127.0.0.1:17581" } }
            }
          }
        }
        """)

        try assertServeConflict("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "old-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Path": "/var/www" } }
            }
          }
        }
        """)

        try assertServeConflict("""
        {
          "TCP": { "7443": { "TCPForward": "127.0.0.1:17581" } }
        }
        """)

        try assertServeConflict("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {}
        }
        """)

        try assertServeConflict("""
        {
          "TCP": { "7443": { "HTTPS": true } },
          "Web": {
            "new-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } }
            },
            "other-mac.tail12345.ts.net:7443": {
              "Handlers": { "/": { "Proxy": "http://127.0.0.1:9000" } }
            }
          }
        }
        """)

        for funnelJSON in [
            #"{ "AllowFunnel": { "new-mac.tail12345.ts.net:7443": true } }"#,
            #"{ "AllowFunnel": { "old-mac.tail12345.ts.net:7443": true } }"#,
            #"{ "AllowFunnel": { "old-mac.tail12345.ts.net:7443": true }, "TCP": { "7443": { "HTTPS": true } }, "Web": { "old-mac.tail12345.ts.net:7443": { "Handlers": { "/": { "Proxy": "http://127.0.0.1:17581" } } } } }"#
        ] {
            let cfg = try decodeServeJSON(funnelJSON)
            XCTAssertThrowsError(try TSAccess.evaluateServeConfig(cfg, authority: "new-mac.tail12345.ts.net:7443")) { error in
                XCTAssertEqual(
                    error.localizedDescription,
                    "Tailscale port 7443 is public. TailRemote requires a private Serve route."
                )
            }
        }
    }
}
