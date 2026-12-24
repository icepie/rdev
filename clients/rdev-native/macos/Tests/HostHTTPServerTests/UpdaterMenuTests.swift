import AppKit
import CommonCrypto
import Foundation
import XCTest
@testable import TailRemote

extension AppUpdater {
    @discardableResult
    func checkForUpdates(manual: Bool, showAlerts: Bool = true) async -> String? {
        await withCheckedContinuation { cont in
            self.checkForUpdates(manual: manual, showAlerts: showAlerts) { err in
                cont.resume(returning: err)
            }
        }
    }
}

final class Locked<Value>: @unchecked Sendable {
    private let lock = NSLock()
    private var storage: Value

    init(_ value: Value) { storage = value }

    var value: Value {
        get { lock.withLock { storage } }
        set { lock.withLock { storage = newValue } }
    }

    func withLock<R>(_ body: (inout Value) -> R) -> R {
        lock.withLock { body(&storage) }
    }
}

final class StubUpdaterURLProtocol: URLProtocol, @unchecked Sendable {
    typealias Handler = @Sendable (URLRequest, StubUpdaterURLProtocol) -> Void

    private static let lock = NSLock()
    private static var handler: Handler?

    private let stateLock = NSLock()
    private var stopped = false

    static func installHandler(_ next: Handler?) {
        lock.withLock { handler = next }
    }

    private func performIfActive(_ work: () -> Void) {
        stateLock.withLock {
            guard !stopped else { return }
            work()
        }
    }

    func respond(status: Int = 200, headers: [String: String]? = nil, data: Data? = nil, finish: Bool = true) {
        guard let url = request.url,
              let response = HTTPURLResponse(url: url, statusCode: status, httpVersion: nil, headerFields: headers) else { return }
        performIfActive {
            self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            if let data { self.client?.urlProtocol(self, didLoad: data) }
            if finish { self.client?.urlProtocolDidFinishLoading(self) }
        }
    }

    func sendAndFinish(_ data: Data) {
        performIfActive {
            self.client?.urlProtocol(self, didLoad: data)
            self.client?.urlProtocolDidFinishLoading(self)
        }
    }

    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        let currentHandler = Self.lock.withLock { Self.handler }
        guard let currentHandler else {
            performIfActive { self.client?.urlProtocol(self, didFailWithError: URLError(.unknown)) }
            return
        }
        currentHandler(request, self)
    }

    override func stopLoading() {
        stateLock.withLock { stopped = true }
    }
}

@MainActor
final class UpdaterMenuTests: XCTestCase {
    private static var didFinishLaunching = false
    private var delegate: AppDelegate!
    private var updater: AppUpdater!
    private var initialWindowIDs: Set<ObjectIdentifier> = []
    var fixtureRoot: URL!
    private var defaultExecutableURL: URL!

    override func setUp() async throws {
        try await super.setUp()
        let app = NSApplication.shared
        if !Self.didFinishLaunching {
            app.setActivationPolicy(.accessory)
            app.finishLaunching()
            Self.didFinishLaunching = true
        }
        initialWindowIDs = Set(NSApp.windows.map { ObjectIdentifier($0) })
        fixtureRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("TailRemote-UpdaterTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: fixtureRoot, withIntermediateDirectories: true)
        let defaultApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("Applications/TailRemote.app", isDirectory: true),
            version: "2.0.0"
        )
        defaultExecutableURL = defaultApp.appendingPathComponent("Contents/MacOS/TailRemote")
        let execURL = defaultExecutableURL!
        updater = AppUpdater(
            makeSessionConfiguration: {
                let config = URLSessionConfiguration.ephemeral
                config.protocolClasses = [StubUpdaterURLProtocol.self]
                return config
            },
            executableURLProvider: { execURL }
        )
        delegate = AppDelegate(updater: updater)
    }

    override func tearDown() async throws {
        StubUpdaterURLProtocol.installHandler(nil)
        NonModalAlert.dismiss(tag: "update-available")
        delegate?.mainWindow?.window?.close()
        for window in NSApp.windows where !initialWindowIDs.contains(ObjectIdentifier(window)) {
            if window.level == .floating {
                dismissAlertWindow(window)
            } else {
                window.close()
            }
        }
        delegate = nil
        updater = nil
        if let fixtureRoot {
            try? FileManager.default.removeItem(at: fixtureRoot)
            self.fixtureRoot = nil
        }
        defaultExecutableURL = nil
        try await super.tearDown()
    }

    @discardableResult
    func createAppBundle(
        at appURL: URL,
        version: String? = "2.0.0",
        bundleID: String = InstalledAppBundle.expectedBundleIdentifier,
        packageType: String = InstalledAppBundle.expectedPackageType,
        executableName: String = "TailRemote",
        actualExecutableName: String? = nil,
        adHocSign: Bool = false
    ) throws -> URL {
        let fm = FileManager.default
        let contentsURL = appURL.appendingPathComponent("Contents", isDirectory: true)
        let macosURL = contentsURL.appendingPathComponent("MacOS", isDirectory: true)
        try fm.createDirectory(at: macosURL, withIntermediateDirectories: true)

        var plist: [String: Any] = [
            "CFBundleIdentifier": bundleID,
            "CFBundlePackageType": packageType,
            "CFBundleExecutable": executableName,
        ]
        if let version {
            plist["CFBundleShortVersionString"] = version
        }
        let plistData = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
        try plistData.write(to: contentsURL.appendingPathComponent("Info.plist"))

        let binName = actualExecutableName ?? executableName
        let execURL = macosURL.appendingPathComponent(binName)
        if adHocSign {
            try fm.copyItem(at: URL(fileURLWithPath: "/usr/bin/true"), to: execURL)
            let sign = Process()
            sign.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
            sign.arguments = ["--force", "--deep", "--sign", "-", appURL.path]
            try sign.run()
            sign.waitUntilExit()
            XCTAssertEqual(sign.terminationStatus, 0, "Expected ad-hoc codesign to succeed")
        } else {
            try Data("#!/bin/sh\nexit 0\n".utf8).write(to: execURL)
            try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: execURL.path)
        }
        return appURL
    }

    func makeTestUpdater(executableURL: URL?) -> AppUpdater {
        AppUpdater(
            makeSessionConfiguration: {
                let config = URLSessionConfiguration.ephemeral
                config.protocolClasses = [StubUpdaterURLProtocol.self]
                return config
            },
            executableURLProvider: { executableURL }
        )
    }

    func exitedPID() throws -> Int32 {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/true")
        try proc.run()
        proc.waitUntilExit()
        return proc.processIdentifier
    }

    func sha256Hex(of fileURL: URL) throws -> String {
        let data = try Data(contentsOf: fileURL)
        var digest = [UInt8](repeating: 0, count: Int(CC_SHA256_DIGEST_LENGTH))
        data.withUnsafeBytes { ptr in
            if let base = ptr.baseAddress {
                CC_SHA256(base, CC_LONG(ptr.count), &digest)
            }
        }
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    func zipDirectory(_ dirURL: URL, to zipURL: URL) throws {
        let ditto = Process()
        ditto.executableURL = URL(fileURLWithPath: "/usr/bin/ditto")
        ditto.arguments = ["-c", "-k", "--keepParent", dirURL.path, zipURL.path]
        try ditto.run()
        ditto.waitUntilExit()
        XCTAssertEqual(ditto.terminationStatus, 0, "Expected ditto zip creation to succeed")
    }

    func manifestJSON(version: String) -> Data {
        let payload: [String: Any] = [
            "version": version,
            "notes": "Test release notes",
            "platforms": [
                "macos": [
                    "version": version,
                    "url": "https://updates.tailremote.com/downloads/TailRemote-\(version).zip",
                    "sha256": String(repeating: "a", count: 64),
                ],
            ],
        ]
        return try! JSONSerialization.data(withJSONObject: payload)
    }

    private func clickMenuItem(
        file: StaticString = #filePath,
        line: UInt = #line,
        matching predicate: (NSMenuItem) -> Bool
    ) throws {
        let menu = NSMenu()
        delegate.menuNeedsUpdate(menu)
        let index = try XCTUnwrap(menu.items.firstIndex(where: predicate), "Expected matching menu item", file: file, line: line)
        menu.performActionForItem(at: index)
    }

    private func clickMenuItem(titled title: String, file: StaticString = #filePath, line: UInt = #line) throws {
        try clickMenuItem(file: file, line: line) { $0.title == title }
    }

    private func waitUntil(
        timeout: TimeInterval = 5.0,
        _ condition: @escaping @MainActor () -> Bool
    ) async -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if condition() { return true }
            try? await Task.sleep(for: .milliseconds(25))
        }
        return condition()
    }

    private var hubViewController: HubViewController? {
        delegate.mainWindow?.window?.contentViewController as? HubViewController
    }

    private func floatingAlertWindows() -> [NSWindow] {
        NSApp.windows.filter {
            !initialWindowIDs.contains(ObjectIdentifier($0))
                && $0 !== delegate.mainWindow?.window
                && $0.isVisible
                && $0.level == .floating
        }
    }

    private func dismissAlertWindow(_ window: NSWindow) {
        func findButton(in view: NSView) -> NSButton? {
            if let button = view as? NSButton { return button }
            for sub in view.subviews {
                if let found = findButton(in: sub) { return found }
            }
            return nil
        }
        if let contentView = window.contentView, let button = findButton(in: contentView) {
            button.performClick(nil)
        } else {
            window.orderOut(nil)
        }
    }

    private func closeFloatingAlerts() {
        for window in floatingAlertWindows() {
            dismissAlertWindow(window)
        }
    }

    func testMenuUpdateAvailableStartsInstallAndShowsProgress() async throws {
        let version = "99.0.0"
        let manifestURL = AppUpdater.manifestURL
        let manifestData = manifestJSON(version: version)
        let downloadStarted = Locked(false)
        let releaseDownload = DispatchSemaphore(value: 0)
        defer { releaseDownload.signal() }

        StubUpdaterURLProtocol.installHandler { request, proto in
            if request.url == manifestURL {
                proto.respond(headers: ["Content-Type": "application/json"], data: manifestData)
                return
            }
            proto.respond(headers: ["Content-Length": "4096"], data: Data(repeating: 0x41, count: 2048), finish: false)
            downloadStarted.value = true
            DispatchQueue.global().async {
                _ = releaseDownload.wait(timeout: .now() + 5)
                proto.sendAndFinish(Data(repeating: 0x42, count: 2048))
            }
        }

        // Background discovery populates .available while MainWindow is closed.
        await updater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(updater.availableRelease?.version, version)
        XCTAssertNil(delegate.mainWindow)

        try clickMenuItem(titled: AppLanguage.t("menu.updateAvailable", ["version": version]))

        XCTAssertTrue(delegate.mainWindow?.window?.isVisible == true)
        let alert = try XCTUnwrap(NonModalAlert.activeAlert(tag: "update-available"))
        XCTAssertEqual(alert.messageText, AppLanguage.t("update.availableTitle", ["version": version]))
        XCTAssertEqual(alert.informativeText, "Test release notes")
        XCTAssertEqual(alert.buttons.map(\.title), [AppLanguage.t("update.now"), AppLanguage.t("update.later")])
        XCTAssertEqual(updater.availableRelease?.version, version)

        // Clicking a second time while visible must not create a duplicate alert.
        try clickMenuItem(titled: AppLanguage.t("menu.updateAvailable", ["version": version]))
        XCTAssertTrue(NonModalAlert.activeAlert(tag: "update-available") === alert)

        // Clicking Later dismisses the alert and keeps the update icon intact.
        XCTAssertTrue(NonModalAlert.clickButton(tag: "update-available", index: 1))
        XCTAssertNil(NonModalAlert.activeAlert(tag: "update-available"))
        XCTAssertEqual(updater.availableRelease?.version, version)
        XCTAssertTrue(hubViewController?.currentFooterUpdateView is HubActionControl)

        // Reopen via footer icon and confirm Update Now to start download.
        let footerBtn = try XCTUnwrap(hubViewController?.currentFooterUpdateView as? HubActionControl)
        footerBtn.onClick?()
        XCTAssertNotNil(NonModalAlert.activeAlert(tag: "update-available"))
        XCTAssertTrue(NonModalAlert.clickButton(tag: "update-available", index: 0))

        if case .downloading(let activeVersion, _) = updater.state {
            XCTAssertEqual(activeVersion, version)
        } else {
            XCTFail("Expected .downloading state immediately after clicking Update Available, got \(updater.state)")
        }

        let started = await waitUntil { downloadStarted.value }
        XCTAssertTrue(started, "Expected download request to start")

        let showedProgressRing = await waitUntil {
            guard let ring = self.hubViewController?.currentFooterUpdateView as? CustomDrawView,
                  let tip = ring.toolTip else { return false }
            return tip.contains(version) && tip.contains("%")
        }
        XCTAssertTrue(showedProgressRing, "Expected footer progress ring with version and percentage tooltip")

        // Release download with intentionally mismatched SHA-256 so real verifySHA256 fails safely.
        releaseDownload.signal()

        let reachedErrorState = await waitUntil {
            if case .error = self.updater.state {
                return self.hubViewController?.currentFooterUpdateView is HubActionControl
            }
            return false
        }
        XCTAssertTrue(reachedErrorState, "Expected SHA-256 verification failure to transition footer to retry button")
    }

    func testMenuHidesUpdateItemWhenIdleCheckingOrError() async throws {
        let version = "99.1.0"
        let manifestData = manifestJSON(version: version)
        let manifestRequested = Locked(false)
        let releaseManifest = DispatchSemaphore(value: 0)
        defer { releaseManifest.signal() }

        StubUpdaterURLProtocol.installHandler { _, proto in
            manifestRequested.value = true
            DispatchQueue.global().async {
                _ = releaseManifest.wait(timeout: .now() + 5)
                proto.respond(headers: ["Content-Type": "application/json"], data: manifestData)
            }
        }

        func menuTitles() -> [String] {
            let menu = NSMenu()
            delegate.menuNeedsUpdate(menu)
            return menu.items.map(\.title)
        }

        let checkTitle = AppLanguage.t("menu.checkUpdates")
        let availableTitle = AppLanguage.t("menu.updateAvailable", ["version": version])

        // 1. Idle: no update item in menu bar
        XCTAssertEqual(updater.state, .idle)
        XCTAssertFalse(menuTitles().contains(checkTitle))
        XCTAssertFalse(menuTitles().contains(availableTitle))

        // 2. Checking: still hidden
        let checkTask = Task { await updater.checkForUpdates(manual: true, showAlerts: false) }
        let requested = await waitUntil { manifestRequested.value }
        XCTAssertTrue(requested)
        XCTAssertEqual(updater.state, .checking)
        XCTAssertFalse(menuTitles().contains(checkTitle))
        XCTAssertFalse(menuTitles().contains(availableTitle))

        // 3. Available: Update Available item appears dynamically
        releaseManifest.signal()
        _ = await checkTask.value
        XCTAssertTrue(menuTitles().contains(availableTitle))
        XCTAssertFalse(menuTitles().contains(checkTitle))
    }

    func testMenuClickDuringInFlightDownloadReopensWindowWithoutDuplicateDownload() async throws {
        let version = "99.2.0"
        let manifestURL = AppUpdater.manifestURL
        let manifestData = manifestJSON(version: version)
        let downloadCount = Locked(0)
        let downloadStarted = Locked(false)
        let releaseDownload = DispatchSemaphore(value: 0)
        defer { releaseDownload.signal() }

        StubUpdaterURLProtocol.installHandler { request, proto in
            if request.url == manifestURL {
                proto.respond(headers: ["Content-Type": "application/json"], data: manifestData)
                return
            }
            downloadCount.withLock { $0 += 1 }
            proto.respond(headers: ["Content-Length": "4096"], data: Data(repeating: 0x41, count: 1024), finish: false)
            downloadStarted.value = true
            DispatchQueue.global().async {
                _ = releaseDownload.wait(timeout: .now() + 5)
                proto.sendAndFinish(Data(repeating: 0x42, count: 3072))
            }
        }

        await updater.checkForUpdates(manual: false, showAlerts: false)
        try clickMenuItem(titled: AppLanguage.t("menu.updateAvailable", ["version": version]))
        XCTAssertTrue(NonModalAlert.clickButton(tag: "update-available", index: 0))
        let started = await waitUntil { downloadStarted.value }
        XCTAssertTrue(started, "Expected download to start")

        // Close MainWindow while download is still in flight.
        delegate.mainWindow?.window?.close()
        XCTAssertFalse(delegate.mainWindow?.window?.isVisible ?? true)

        try clickMenuItem { $0.title.contains(version) }

        XCTAssertTrue(delegate.mainWindow?.window?.isVisible == true)
        try? await Task.sleep(for: .milliseconds(50))
        XCTAssertEqual(downloadCount.value, 1, "Clicking in-flight update menu item must not start a second download")

        releaseDownload.signal()
        let finished = await waitUntil {
            if case .error = self.updater.state { return true }
            return false
        }
        XCTAssertTrue(finished, "Expected in-flight download to finish and reach error state")
        XCTAssertEqual(downloadCount.value, 1, "Clicking in-flight update menu item must not schedule a second download")

        // Error state hides the menu item again (retry lives in main window footer).
        let menu = NSMenu()
        delegate.menuNeedsUpdate(menu)
        XCTAssertFalse(menu.items.contains { $0.title == AppLanguage.t("menu.checkUpdates") || $0.title.contains(version) })
    }

    func testArm64XzOTASelectedOnMacOS14PlusAndFallsBackToZipOnMacOS13() throws {
        let zipURL = "https://updates.tailremote.com/downloads/TailRemote-2.4.0-arm64.zip"
        let zipSha = String(repeating: "a", count: 64)
        let xzURL = "https://updates.tailremote.com/downloads/TailRemote-2.4.0-arm64.tar.xz"
        let xzSha = String(repeating: "b", count: 64)
        let xzArm64URL = "https://updates.tailremote.com/downloads/TailRemote-2.4.0-arm64-bcj.tar.xz"
        let xzArm64Sha = String(repeating: "c", count: 64)

        let arm64OnlyPayload: [String: Any] = [
            "version": "2.4.0",
            "notes": "Test release notes",
            "platforms": [
                "macos": [
                    "version": "2.4.0",
                    "url": zipURL,
                    "sha256": zipSha,
                    "xzArm64Url": xzArm64URL,
                    "xzArm64Sha256": xzArm64Sha,
                ],
            ],
        ]
        let arm64Manifest = try UpdateManifest(data: JSONSerialization.data(withJSONObject: arm64OnlyPayload))
        let installed = try XCTUnwrap(InstalledAppBundle.resolve(executableURL: defaultExecutableURL))

        let macOS13 = OperatingSystemVersion(majorVersion: 13, minorVersion: 6, patchVersion: 9)
        let macOS14 = OperatingSystemVersion(majorVersion: 14, minorVersion: 0, patchVersion: 0)
        let macOS15 = OperatingSystemVersion(majorVersion: 15, minorVersion: 2, patchVersion: 0)

        XCTAssertFalse(AppUpdater.supportsArm64XzOTA(osVersion: macOS13))
        XCTAssertTrue(AppUpdater.supportsArm64XzOTA(osVersion: macOS14))
        XCTAssertTrue(AppUpdater.supportsArm64XzOTA(osVersion: macOS15))

        let release13 = try XCTUnwrap(updater.release(from: arm64Manifest, installed: installed, osVersion: macOS13))
        XCTAssertEqual(release13.urls.map(\.absoluteString), [zipURL])
        XCTAssertEqual(release13.sha256, zipSha)

        let release14 = try XCTUnwrap(updater.release(from: arm64Manifest, installed: installed, osVersion: macOS14))
        XCTAssertEqual(release14.urls.map(\.absoluteString), [xzArm64URL])
        XCTAssertEqual(release14.sha256, xzArm64Sha)

        let legacyXzPayload: [String: Any] = [
            "version": "2.4.0",
            "notes": "Test release notes",
            "platforms": [
                "macos": [
                    "version": "2.4.0",
                    "url": zipURL,
                    "sha256": zipSha,
                    "xzUrl": xzURL,
                    "xzSha256": xzSha,
                ],
            ],
        ]
        let legacyManifest = try UpdateManifest(data: JSONSerialization.data(withJSONObject: legacyXzPayload))
        let legacy13 = try XCTUnwrap(updater.release(from: legacyManifest, installed: installed, osVersion: macOS13))
        XCTAssertEqual(legacy13.urls.map(\.absoluteString), [xzURL])
        XCTAssertEqual(legacy13.sha256, xzSha)
    }
}
