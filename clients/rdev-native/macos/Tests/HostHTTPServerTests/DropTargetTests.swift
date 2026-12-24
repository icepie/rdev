import Foundation
import XCTest
@testable import TailRemote

final class DropTargetTests: XCTestCase {
    @MainActor
    func testValidateFolderDestinationRequiresLiveProbeAndRejectsUnprobedHomeTraversalAndSymlinks() throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent("tailremote-drop-test-\(UUID().uuidString)", isDirectory: true)
        defer { try? fm.removeItem(at: root) }

        let projectsDir = root.appendingPathComponent("Projects", isDirectory: true)
        let unprobedDir = root.appendingPathComponent("Unprobed", isDirectory: true)
        let symlinkDir = root.appendingPathComponent("link-to-projects", isDirectory: true)

        try fm.createDirectory(at: projectsDir, withIntermediateDirectories: true)
        try fm.createDirectory(at: unprobedDir, withIntermediateDirectories: true)
        try fm.createSymbolicLink(at: symlinkDir, withDestinationURL: projectsDir)

        let transfer = PlatformTransfer()

        // 1. Unprobed directory (even inside real $HOME like NSHomeDirectory()) must be REJECTED.
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(NSHomeDirectory(), percentDecode: false)
        ) { err in
            XCTAssertEqual((err as? PlatformError)?.status, 403)
        }
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(projectsDir.path, percentDecode: false)
        ) { err in
            XCTAssertEqual((err as? PlatformError)?.status, 403)
        }
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(unprobedDir.path, percentDecode: false)
        )

        // 2. Registering the probed folder permits ONLY that canonical directory.
        XCTAssertNotNil(transfer.registerProbedFolder(projectsDir.path))
        let resolvedProbed = try transfer.validateFolderDestination(projectsDir.path, percentDecode: false)
        XCTAssertEqual(resolvedProbed.path, projectsDir.resolvingSymlinksInPath().standardizedFileURL.path)

        // Sibling unprobed directory remains rejected.
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(unprobedDir.path, percentDecode: false)
        )

        // 3. Rejects .. traversal, relative paths, symlinks (even to a probed target), and missing paths.
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(root.path + "/Projects/../Projects", percentDecode: false)
        )
        XCTAssertThrowsError(
            try transfer.validateFolderDestination("relative/path", percentDecode: false)
        )
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(symlinkDir.path, percentDecode: false)
        )
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(root.path + "/does-not-exist", percentDecode: false)
        )
    }

    @MainActor
    func testCreateUploadFileToProbedFolderWritesIntoExactDirectory() throws {
        let fm = FileManager.default
        let targetDir = fm.temporaryDirectory.appendingPathComponent("tailremote-folder-upload-\(UUID().uuidString)", isDirectory: true)
        defer { try? fm.removeItem(at: targetDir) }
        try fm.createDirectory(at: targetDir, withIntermediateDirectories: true)

        let transfer = PlatformTransfer()
        let encodedPath = targetDir.path.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed)!

        // Missing destinationPath for destination=folder must fail with 400.
        XCTAssertThrowsError(
            try transfer.createUploadFile(filename: "note.txt", destination: "folder", destinationPath: nil)
        )

        // Register probed folder and upload into it.
        XCTAssertNotNil(transfer.registerProbedFolder(targetDir.path))
        let (fileURL, handle, relPath) = try transfer.createUploadFile(
            filename: "report.pdf",
            destination: "folder",
            destinationPath: encodedPath
        )
        try handle?.write(contentsOf: Data("hello".utf8))
        try handle?.close()
        XCTAssertEqual(fileURL.deletingLastPathComponent().resolvingSymlinksInPath().path, targetDir.resolvingSymlinksInPath().path)
        XCTAssertEqual(relPath, "report.pdf")
        XCTAssertEqual(try Data(contentsOf: fileURL), Data("hello".utf8))
    }

    @MainActor
    func testDropTargetEndpointValidatesCoordsAndReturnsPayload() async throws {
        let host = HostController()

        // Missing query params -> 400.
        let badGet = HostRequest(
            method: "GET",
            path: "/api/drop-target",
            body: Data(),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581",
            query: ["x": "0.5"]
        )
        let badGetResp = await host.handle(badGet)
        XCTAssertEqual(badGetResp.status, 400)

        // NaN coordinate -> 400.
        let nanGet = HostRequest(
            method: "GET",
            path: "/api/drop-target",
            body: Data(),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581",
            query: ["x": "nan", "y": "0.5"]
        )
        let nanGetResp = await host.handle(nanGet)
        XCTAssertEqual(nanGetResp.status, 400)

        // Valid GET -> 200 with kind, label, pasteShortcut.
        let okGet = HostRequest(
            method: "GET",
            path: "/api/drop-target",
            body: Data(),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581",
            query: ["x": "0.5", "y": "0.5"]
        )
        let okGetResp = await host.handle(okGet)
        XCTAssertEqual(okGetResp.status, 200)
        let json = try XCTUnwrap(try JSONSerialization.jsonObject(with: okGetResp.body) as? [String: Any])
        let kind = try XCTUnwrap(json["kind"] as? String)
        XCTAssertTrue(["folder", "desktop", "app", "downloads"].contains(kind), "Unexpected kind: \(kind)")
        XCTAssertNotNil(json["label"] as? String)
        XCTAssertEqual(json["pasteShortcut"] as? String, "⌘V")

        // Valid POST -> 200.
        let okPost = HostRequest(
            method: "POST",
            path: "/api/drop-target",
            body: Data("{\"x\":0.25,\"y\":0.75}".utf8),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581"
        )
        let okPostResp = await host.handle(okPost)
        XCTAssertEqual(okPostResp.status, 200)
    }

    func testParseRFC3339AndRelativeTime() async {
        XCTAssertNil(PeerDiscovery.parseRFC3339(nil))
        XCTAssertNil(PeerDiscovery.parseRFC3339(""))
        XCTAssertNil(PeerDiscovery.parseRFC3339("0001-01-01T00:00:00Z"))
        XCTAssertNil(PeerDiscovery.parseRFC3339("not-a-timestamp"))

        let d1 = PeerDiscovery.parseRFC3339("2026-04-10T14:23:45Z")
        let d2 = PeerDiscovery.parseRFC3339("2026-04-10T14:23:45.123456Z")
        let d3 = PeerDiscovery.parseRFC3339("2026-04-10T16:23:45+02:00")
        XCTAssertNotNil(d1)
        XCTAssertEqual(d1, d2)
        XCTAssertEqual(d1, d3)

        await MainActor.run {
            let lang = AppLanguage.shared
            let saved = lang.overrideCode
            defer { lang.overrideCode = saved }
            let now = Date(timeIntervalSince1970: 1_775_831_025)

            lang.overrideCode = "en"
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-30), now: now), "just now")
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-300), now: now), "5m ago")
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-7200), now: now), "2h ago")
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-172_800), now: now), "2d ago")

            lang.overrideCode = "zh-Hans"
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-7200), now: now), "2 小时前")

            lang.overrideCode = "ja"
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-7200), now: now), "2時間前")
        }
    }

    func testCompatibleDisplayModesFilteringAndDedup() {
        let current = PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 3840, pixelHeight: 2160, refreshRate: 120)
        let candidates: [(mode: PlatformDisplayMode, usable: Bool)] = [
            // Duplicate of current at another rate
            (PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 3840, pixelHeight: 2160, refreshRate: 60), true),
            // Compatible 1x mode at 60 Hz
            (PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 1920, pixelHeight: 1080, refreshRate: 60), true),
            // Duplicate 1x mode at 120 Hz
            (PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 1920, pixelHeight: 1080, refreshRate: 120), true),
            // Incompatible 30 Hz mode (below 60 Hz floor)
            (PlatformDisplayMode(width: 2560, height: 1440, pixelWidth: 5120, pixelHeight: 2880, refreshRate: 30), true),
            // Unusable for desktop GUI
            (PlatformDisplayMode(width: 1280, height: 720, pixelWidth: 1280, pixelHeight: 720, refreshRate: 60), false),
            // Non-1x/2x fractional scale
            (PlatformDisplayMode(width: 1000, height: 500, pixelWidth: 1500, pixelHeight: 750, refreshRate: 60), true),
            // Compatible 2x mode at 60 Hz
            (PlatformDisplayMode(width: 1440, height: 900, pixelWidth: 2880, pixelHeight: 1800, refreshRate: 60), true),
        ]

        let modes = PlatformDisplayMode.compatibleModes(current: current, candidates: candidates, swap: false)
        XCTAssertEqual(modes, [
            [1920, 1080, 2],
            [1920, 1080, 1],
            [1440, 900, 2],
        ])

        let swapped = PlatformDisplayMode.compatibleModes(current: current, candidates: candidates, swap: true)
        XCTAssertEqual(swapped, [
            [1080, 1920, 2],
            [1080, 1920, 1],
            [900, 1440, 2],
        ])

        // 0 Hz (unspecified) matches 0 Hz and >= 60 Hz, rejects 30 Hz
        XCTAssertTrue(PlatformDisplayMode.isRefreshRateCompatible(0, with: 0))
        XCTAssertTrue(PlatformDisplayMode.isRefreshRateCompatible(60, with: 0))
        XCTAssertFalse(PlatformDisplayMode.isRefreshRateCompatible(30, with: 0))
    }

    func testParseLocalDirectoryURLHandlesPercentEncodingUnicodeSchemesAndPermissions() throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent("tailremote-ax-url-\(UUID().uuidString)", isDirectory: true)
        defer { try? fm.removeItem(at: root) }

        let cjkDir = root.appendingPathComponent("Drop Test 测试目录 日本語", isDirectory: true)
        let regularFile = root.appendingPathComponent("readme.txt")
        let readOnlyDir = root.appendingPathComponent("ReadOnly", isDirectory: true)
        let appPackage = root.appendingPathComponent("Fake.app", isDirectory: true)

        try fm.createDirectory(at: cjkDir, withIntermediateDirectories: true)
        try fm.createDirectory(at: readOnlyDir, withIntermediateDirectories: true)
        try fm.createDirectory(at: appPackage, withIntermediateDirectories: true)
        try Data("hi".utf8).write(to: regularFile)

        try fm.setAttributes([.posixPermissions: 0o555], ofItemAtPath: readOnlyDir.path)
        defer { try? fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: readOnlyDir.path) }

        let canonicalCJK = cjkDir.resolvingSymlinksInPath().standardizedFileURL

        // 1. Percent-encoded file:// URL with spaces & CJK (with and without trailing slash)
        let encodedWithSlash = cjkDir.absoluteString
        XCTAssertTrue(encodedWithSlash.hasPrefix("file:///"))
        XCTAssertEqual(DropTargetProbe.parseLocalDirectoryURL(encodedWithSlash)?.path, canonicalCJK.path)

        let encodedNoSlash = encodedWithSlash.hasSuffix("/") ? String(encodedWithSlash.dropLast()) : encodedWithSlash
        XCTAssertEqual(DropTargetProbe.parseLocalDirectoryURL(encodedNoSlash)?.path, canonicalCJK.path)

        // 2. file://localhost/... is accepted; remote host is rejected
        let localhostURL = encodedNoSlash.replacingOccurrences(of: "file:///", with: "file://localhost/")
        XCTAssertEqual(DropTargetProbe.parseLocalDirectoryURL(localhostURL)?.path, canonicalCJK.path)

        let remoteHostURL = encodedNoSlash.replacingOccurrences(of: "file:///", with: "file://evil.example.com/")
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(remoteHostURL))

        // 3. attributeValue helper handles URL, NSURL, String, and rejects other types
        XCTAssertEqual(DropTargetProbe.parseLocalDirectoryURL(attributeValue: cjkDir)?.path, canonicalCJK.path)
        XCTAssertEqual(DropTargetProbe.parseLocalDirectoryURL(attributeValue: cjkDir as NSURL)?.path, canonicalCJK.path)
        XCTAssertEqual(DropTargetProbe.parseLocalDirectoryURL(attributeValue: encodedWithSlash)?.path, canonicalCJK.path)
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(attributeValue: nil))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(attributeValue: 42))

        // 4. Rejects non-file schemes, empty/whitespace, and bare paths
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(""))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL("   \n  "))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL("https://example.com/folder"))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL("http://localhost/tmp"))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL("smb://server/share"))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL("afp://server/share"))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL("javascript:alert(1)"))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(cjkDir.path))

        // 5. Rejects regular files and non-existent paths
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(regularFile.absoluteString))
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(root.appendingPathComponent("MissingDir").absoluteString))

        // 6. Rejects non-writable directories (when not running as root)
        if geteuid() != 0 {
            XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(readOnlyDir.absoluteString))
        }

        // 7. Package rejection (.app bundle) when rejectPackages == true
        XCTAssertNil(DropTargetProbe.parseLocalDirectoryURL(appPackage.absoluteString, rejectPackages: true))
        XCTAssertNotNil(DropTargetProbe.parseLocalDirectoryURL(appPackage.absoluteString, rejectPackages: false))
    }

    @MainActor
    func testPasteAtAbortsWhenTargetActivationFailsOrMismatches() async {
        // 1. Target PID never becomes frontmost -> clicks BEFORE activate, returns false and NEVER fires Cmd+V.
        var order: [String] = []
        var activateCalled: [pid_t] = []
        var pasteCount = 0
        let failedResult = await DropTargetProbe.performPasteWithActivationCheck(
            targetPID: 4242,
            activate: {
                order.append("activate")
                activateCalled.append($0)
            },
            postClick: {
                order.append("click")
                return true
            },
            frontmostPID: { 9999 },
            postPasteShortcut: { pasteCount += 1; return true },
            timeoutSeconds: 0.03,
            initialSettleMs: 5,
            pollIntervalMs: 5
        )
        XCTAssertFalse(failedResult)
        XCTAssertEqual(order, ["click", "activate"], "Click must happen strictly before activate so the hovered window is raised")
        XCTAssertEqual(activateCalled, [4242])
        XCTAssertEqual(pasteCount, 0, "Cmd+V must NOT fire when target app is not frontmost")

        // 2. Target PID becomes frontmost during poll -> activates, clicks, and fires Cmd+V.
        var polls = 0
        var activate2 = 0
        var paste2 = 0
        let okResult = await DropTargetProbe.performPasteWithActivationCheck(
            targetPID: 4242,
            activate: { _ in activate2 += 1 },
            postClick: { true },
            frontmostPID: {
                polls += 1
                return polls >= 3 ? 4242 : 1111
            },
            postPasteShortcut: { paste2 += 1; return true },
            timeoutSeconds: 0.10,
            initialSettleMs: 5,
            pollIntervalMs: 5
        )
        XCTAssertTrue(okResult)
        XCTAssertEqual(activate2, 1)
        XCTAssertEqual(paste2, 1)

        // 3. Target PID is already frontmost -> skips activate, clicks, and fires Cmd+V.
        var activate3 = 0
        var paste3 = 0
        let alreadyFront = await DropTargetProbe.performPasteWithActivationCheck(
            targetPID: 4242,
            activate: { _ in activate3 += 1 },
            postClick: { true },
            frontmostPID: { 4242 },
            postPasteShortcut: { paste3 += 1; return true },
            timeoutSeconds: 0.05,
            initialSettleMs: 0,
            pollIntervalMs: 5
        )
        XCTAssertTrue(alreadyFront)
        XCTAssertEqual(activate3, 0)
        XCTAssertEqual(paste3, 1)

        // 4. Missing targetPID (nil) -> returns false immediately without clicking or posting Cmd+V.
        var activateNil = 0
        var clickNil = 0
        var pasteNil = 0
        let nilResult = await DropTargetProbe.performPasteWithActivationCheck(
            targetPID: nil,
            activate: { _ in activateNil += 1 },
            postClick: { clickNil += 1; return true },
            frontmostPID: { 1234 },
            postPasteShortcut: { pasteNil += 1; return true },
            timeoutSeconds: 0.05,
            initialSettleMs: 0,
            pollIntervalMs: 5
        )
        XCTAssertFalse(nilResult)
        XCTAssertEqual(activateNil, 0)
        XCTAssertEqual(clickNil, 0)
        XCTAssertEqual(pasteNil, 0, "Cmd+V must NOT fire when targetPID is nil")
    }

    @MainActor
    func testPostCommandVPasteEventsAllocatesAllFourBeforePosting() async {
        // 1. If the 4th event (cmdUp) fails to allocate, 0 events are posted and returns false.
        var created = 0
        var postedCount = 0
        let partialFail = await DropTargetProbe.postCommandVPasteEvents(
            makeKeyEvent: { key, down in
                created += 1
                if created == 4 { return nil }
                return CGEvent(keyboardEventSource: nil, virtualKey: key, keyDown: down)
            },
            post: { _ in postedCount += 1 },
            keyHoldMs: 0
        )
        XCTAssertFalse(partialFail)
        XCTAssertEqual(postedCount, 0, "No events may be posted if any of the 4 CGEvents fails to allocate")

        // 2. When all 4 allocate, posts 4 events in order (flagsChanged down, keyDown, keyUp, flagsChanged up).
        var postedTypes: [CGEventType] = []
        let ok = await DropTargetProbe.postCommandVPasteEvents(
            makeKeyEvent: { key, down in
                CGEvent(keyboardEventSource: nil, virtualKey: key, keyDown: down)
            },
            post: { postedTypes.append($0.type) },
            keyHoldMs: 0
        )
        XCTAssertTrue(ok)
        XCTAssertEqual(postedTypes, [.flagsChanged, .keyDown, .keyUp, .flagsChanged])
    }
}
