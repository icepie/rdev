import Foundation
import XCTest
@testable import TailRemote

extension UpdaterMenuTests {
    func testSemVerStrictness() {
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "2.0.0"))
        XCTAssertFalse(SemVer.isNewer("1.9.9", than: "2.0.0"))
        XCTAssertTrue(SemVer.isNewer("2.0.1", than: "2.0.0"))
        XCTAssertTrue(SemVer.isNewer("v2.1.0", than: "2.0.0"))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: ""))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "unknown"))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "1..0"))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "garbage"))
        XCTAssertFalse(SemVer.isNewer("garbage", than: "2.0.0"))
    }

    func testExecutableSymlinkResolutionAndEqualVersionRejection() async throws {
        let fm = FileManager.default
        let realAppsDir = fixtureRoot.appendingPathComponent("RealApps", isDirectory: true)
        let realApp = try createAppBundle(
            at: realAppsDir.appendingPathComponent("TailRemote.app", isDirectory: true),
            version: "2.0.0"
        )
        let realExec = realApp.appendingPathComponent("Contents/MacOS/TailRemote")
        let brewBin = fixtureRoot.appendingPathComponent("homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)

        // Direct symlink from homebrew/bin/tailremote -> RealApps/TailRemote.app/Contents/MacOS/TailRemote
        let directLink = brewBin.appendingPathComponent("tailremote")
        try fm.createSymbolicLink(at: directLink, withDestinationURL: realExec)

        // Chained symlink
        let chainedLink = brewBin.appendingPathComponent("tailremote-chain")
        try fm.createSymbolicLink(at: chainedLink, withDestinationURL: directLink)

        // Symlinked .app parent directory
        let linkedAppsDir = fixtureRoot.appendingPathComponent("LinkedApps", isDirectory: true)
        try fm.createSymbolicLink(at: linkedAppsDir, withDestinationURL: realAppsDir)
        let viaLinkedApp = linkedAppsDir.appendingPathComponent("TailRemote.app/Contents/MacOS/TailRemote")

        let expectedCanonicalApp = try XCTUnwrap(InstalledAppBundle.resolve(executableURL: realExec))
        for candidate in [directLink, chainedLink, viaLinkedApp] {
            let resolved = InstalledAppBundle.resolve(executableURL: candidate)
            XCTAssertEqual(resolved, expectedCanonicalApp)
            XCTAssertEqual(resolved?.version, "2.0.0")
        }

        let symlinkUpdater = makeTestUpdater(executableURL: directLink)
        XCTAssertEqual(symlinkUpdater.currentVersion, "2.0.0")

        // Equal version (2.0.0) must stay idle
        let equalManifest = manifestJSON(version: "2.0.0")
        StubUpdaterURLProtocol.installHandler { _, proto in
            proto.respond(headers: ["Content-Type": "application/json"], data: equalManifest)
        }
        await symlinkUpdater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(symlinkUpdater.state, .idle)

        // Newer version (2.1.0) must become available
        let newerManifest = manifestJSON(version: "2.1.0")
        StubUpdaterURLProtocol.installHandler { _, proto in
            proto.respond(headers: ["Content-Type": "application/json"], data: newerManifest)
        }
        await symlinkUpdater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(symlinkUpdater.availableRelease?.version, "2.1.0")
    }

    func testOrdinaryDirectoryAndMalformedBundlesAreRejected() async throws {
        let fm = FileManager.default
        let brewBin = fixtureRoot.appendingPathComponent("ordinary/homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)
        let standaloneExec = brewBin.appendingPathComponent("tailremote")
        let brewSentinel = brewBin.appendingPathComponent("brew")
        let gitSentinel = brewBin.appendingPathComponent("git")
        try Data("#!/bin/sh\nexit 0\n".utf8).write(to: standaloneExec)
        try Data("brew-sentinel".utf8).write(to: brewSentinel)
        try Data("git-sentinel".utf8).write(to: gitSentinel)

        XCTAssertNil(InstalledAppBundle.resolve(executableURL: standaloneExec))
        let standaloneUpdater = makeTestUpdater(executableURL: standaloneExec)
        XCTAssertNotEqual(standaloneUpdater.currentVersion, "1.0.0")

        let networkHit = Locked(false)
        StubUpdaterURLProtocol.installHandler { _, proto in
            networkHit.value = true
            proto.respond(headers: ["Content-Type": "application/json"], data: Data())
        }

        // Automatic check stays quietly .idle without hitting network
        await standaloneUpdater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(standaloneUpdater.state, .idle)
        XCTAssertFalse(networkHit.value)

        // Manual check returns clear error without hitting network
        let manualError = await standaloneUpdater.checkForUpdates(manual: true, showAlerts: false)
        XCTAssertNotNil(manualError)
        XCTAssertEqual(standaloneUpdater.state, .idle)
        XCTAssertFalse(networkHit.value)

        // Direct install fails immediately before download and leaves sentinel files untouched
        let fakeRelease = UpdateRelease(
            version: "99.0.0",
            notes: "",
            urls: [URL(string: "https://updates.tailremote.com/downloads/TailRemote-99.0.0.zip")!],
            sha256: String(repeating: "a", count: 64)
        )
        standaloneUpdater.install(release: fakeRelease)
        if case .error = standaloneUpdater.state {} else {
            XCTFail("Expected .error when installing outside valid TailRemote.app, got \(standaloneUpdater.state)")
        }
        XCTAssertFalse(networkHit.value)
        XCTAssertEqual(try String(contentsOf: brewSentinel, encoding: .utf8), "brew-sentinel")
        XCTAssertEqual(try String(contentsOf: gitSentinel, encoding: .utf8), "git-sentinel")

        // Malformed bundles must be rejected
        let wrongID = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("WrongID.app", isDirectory: true),
            bundleID: "com.example.other"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: wrongID))

        let wrongType = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("WrongType.app", isDirectory: true),
            packageType: "FMWK"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: wrongType))

        let traversalExec = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("TraversalExec.app", isDirectory: true),
            executableName: "../MacOS/TailRemote",
            actualExecutableName: "TailRemote"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: traversalExec))

        let missingVersion = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("MissingVer.app", isDirectory: true),
            version: nil
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: missingVersion))

        let badVersion = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("BadVer.app", isDirectory: true),
            version: "not-a-semver"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: badVersion))

        // Symlinked Info.plist must be rejected
        let symlinkPlistApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("SymlinkPlist.app", isDirectory: true)
        )
        let realPlistCopy = fixtureRoot.appendingPathComponent("external-Info.plist")
        let plistPath = symlinkPlistApp.appendingPathComponent("Contents/Info.plist")
        try fm.moveItem(at: plistPath, to: realPlistCopy)
        try fm.createSymbolicLink(at: plistPath, withDestinationURL: realPlistCopy)
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: symlinkPlistApp))

        // Symlinked .app bundle itself must be rejected by validate()
        let symlinkedApp = fixtureRoot.appendingPathComponent("Symlinked.app")
        try fm.createSymbolicLink(
            at: symlinkedApp,
            withDestinationURL: fixtureRoot.appendingPathComponent("Applications/TailRemote.app")
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: symlinkedApp))
    }

    func testSwapHelperRejectsOrdinaryDirectorySymlinkAndWrongBundleID() throws {
        let fm = FileManager.default
        let deadPID = try exitedPID()

        // 1. Ordinary directory (homebrew/bin with sentinel files)
        let brewBin = fixtureRoot.appendingPathComponent("swap-reject/homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)
        let brewSentinel = brewBin.appendingPathComponent("brew")
        let gitSentinel = brewBin.appendingPathComponent("git")
        try Data("brew-ok".utf8).write(to: brewSentinel)
        try Data("git-ok".utf8).write(to: gitSentinel)

        let stage1 = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newApp1 = try createAppBundle(at: stage1.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let proc1 = try AppUpdater.launchSwapHelper(
            newAppURL: newApp1,
            targetAppURL: brewBin,
            stageDir: stage1,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        proc1.waitUntilExit()
        XCTAssertNotEqual(proc1.terminationStatus, 0)
        XCTAssertEqual(try String(contentsOf: brewSentinel, encoding: .utf8), "brew-ok")
        XCTAssertEqual(try String(contentsOf: gitSentinel, encoding: .utf8), "git-ok")
        XCTAssertFalse(fm.fileExists(atPath: stage1.path))
        let parentEntries = try fm.contentsOfDirectory(atPath: brewBin.deletingLastPathComponent().path)
        XCTAssertFalse(parentEntries.contains { $0.contains(".backup-") })

        // 2. Symlinked .app target
        let realTarget = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("swap-symlink/Real.app", isDirectory: true),
            version: "2.0.0"
        )
        let symlinkTarget = fixtureRoot.appendingPathComponent("swap-symlink/TailRemote.app")
        try fm.createSymbolicLink(at: symlinkTarget, withDestinationURL: realTarget)
        let stage2 = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newApp2 = try createAppBundle(at: stage2.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let proc2 = try AppUpdater.launchSwapHelper(
            newAppURL: newApp2,
            targetAppURL: symlinkTarget,
            stageDir: stage2,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        proc2.waitUntilExit()
        XCTAssertNotEqual(proc2.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: realTarget)?.version, "2.0.0")
        XCTAssertFalse(fm.fileExists(atPath: stage2.path))

        // 3. Wrong bundle ID .app target
        let otherApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("swap-wrongid/Other.app", isDirectory: true),
            version: "2.0.0",
            bundleID: "com.example.not-tailremote"
        )
        let stage3 = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newApp3 = try createAppBundle(at: stage3.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let proc3 = try AppUpdater.launchSwapHelper(
            newAppURL: newApp3,
            targetAppURL: otherApp,
            stageDir: stage3,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        proc3.waitUntilExit()
        XCTAssertNotEqual(proc3.terminationStatus, 0)
        XCTAssertTrue(fm.fileExists(atPath: otherApp.appendingPathComponent("Contents/Info.plist").path))
        XCTAssertFalse(fm.fileExists(atPath: stage3.path))
    }

    func testSwapHelperReplacesValidAppAndRollsBackOnRelaunchFailure() throws {
        let fm = FileManager.default
        let deadPID = try exitedPID()

        // Successful replacement preserving sibling homebrew/bin and CLI symlink
        let appsDir = fixtureRoot.appendingPathComponent("swap-ok/Applications", isDirectory: true)
        let targetApp = try createAppBundle(at: appsDir.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.0.0")
        let brewBin = fixtureRoot.appendingPathComponent("swap-ok/homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)
        let brewSentinel = brewBin.appendingPathComponent("brew")
        try Data("brew-preserved".utf8).write(to: brewSentinel)
        let cliSymlink = brewBin.appendingPathComponent("tailremote")
        try fm.createSymbolicLink(at: cliSymlink, withDestinationURL: targetApp.appendingPathComponent("Contents/MacOS/TailRemote"))

        let stageSuccess = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newAppSuccess = try createAppBundle(at: stageSuccess.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")

        let okProc = try AppUpdater.launchSwapHelper(
            newAppURL: newAppSuccess,
            targetAppURL: targetApp,
            stageDir: stageSuccess,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        okProc.waitUntilExit()
        XCTAssertEqual(okProc.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: targetApp)?.version, "2.1.0")
        XCTAssertEqual(InstalledAppBundle.resolve(executableURL: cliSymlink)?.version, "2.1.0")
        XCTAssertEqual(try String(contentsOf: brewSentinel, encoding: .utf8), "brew-preserved")
        XCTAssertFalse(fm.fileExists(atPath: stageSuccess.path))
        let remainingAfterSuccess = try fm.contentsOfDirectory(atPath: appsDir.path)
        XCTAssertFalse(remainingAfterSuccess.contains { $0.contains(".backup-") })

        // Rollback when relaunch fails (/usr/bin/false)
        let rollbackDir = fixtureRoot.appendingPathComponent("swap-rollback/Applications", isDirectory: true)
        let rollbackTarget = try createAppBundle(at: rollbackDir.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.0.0")
        let stageFail = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newAppFail = try createAppBundle(at: stageFail.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")

        let failProc = try AppUpdater.launchSwapHelper(
            newAppURL: newAppFail,
            targetAppURL: rollbackTarget,
            stageDir: stageFail,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/false"
        )
        failProc.waitUntilExit()
        XCTAssertNotEqual(failProc.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: rollbackTarget)?.version, "2.0.0")
        XCTAssertFalse(fm.fileExists(atPath: stageFail.path))
        let remainingAfterRollback = try fm.contentsOfDirectory(atPath: rollbackDir.path)
        XCTAssertFalse(remainingAfterRollback.contains { $0.contains(".backup-") || $0.contains(".new-") })

        // Failed copy onto target volume must leave target untouched, clean up partial staging, and relaunch intact target
        let copyFailDir = fixtureRoot.appendingPathComponent("swap-copyfail/Applications", isDirectory: true)
        let copyFailTarget = try createAppBundle(at: copyFailDir.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.0.0")
        let stageCopyFail = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newAppCopyFail = try createAppBundle(at: stageCopyFail.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let unreadableFile = newAppCopyFail.appendingPathComponent("Contents/unreadable.bin")
        try Data("secret".utf8).write(to: unreadableFile)
        try fm.setAttributes([.posixPermissions: 0o000], ofItemAtPath: unreadableFile.path)
        defer { try? fm.setAttributes([.posixPermissions: 0o644], ofItemAtPath: unreadableFile.path) }

        let relaunchMarker = fixtureRoot.appendingPathComponent("swap-copyfail/relaunch.txt")
        let relaunchRecorder = fixtureRoot.appendingPathComponent("swap-copyfail/record-relaunch.sh")
        try Data("#!/bin/sh\nprintf '%s' \"$1\" > \"\(relaunchMarker.path)\"\nexit 0\n".utf8).write(to: relaunchRecorder)
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: relaunchRecorder.path)

        let copyFailProc = try AppUpdater.launchSwapHelper(
            newAppURL: newAppCopyFail,
            targetAppURL: copyFailTarget,
            stageDir: stageCopyFail,
            pid: deadPID,
            relaunchExecutable: relaunchRecorder.path
        )
        copyFailProc.waitUntilExit()
        XCTAssertNotEqual(copyFailProc.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: copyFailTarget)?.version, "2.0.0")
        XCTAssertEqual(try String(contentsOf: relaunchMarker, encoding: .utf8), copyFailTarget.path)
        XCTAssertFalse(fm.fileExists(atPath: stageCopyFail.path))
        let remainingAfterCopyFail = try fm.contentsOfDirectory(atPath: copyFailDir.path)
        XCTAssertFalse(remainingAfterCopyFail.contains { $0.contains(".backup-") || $0.contains(".new-") })
    }

    func testVerifyAndStageUpdateAcceptsSignedNewerAppAndRejectsInvalidArchive() throws {
        let fm = FileManager.default
        let installedAppURL = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("archive-test/Installed/TailRemote.app", isDirectory: true),
            version: "2.0.0",
            adHocSign: true
        )
        let installed = try XCTUnwrap(InstalledAppBundle.validate(appBundleURL: installedAppURL))

        // Valid ad-hoc signed 2.1.0 archive
        let validApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("archive-test/ValidSrc/TailRemote.app", isDirectory: true),
            version: "2.1.0",
            adHocSign: true
        )
        let validZip = fixtureRoot.appendingPathComponent("archive-test/valid.zip")
        try zipDirectory(validApp, to: validZip)
        let validHex = try sha256Hex(of: validZip)
        let staged = try AppUpdater.verifyAndStageUpdate(zipURL: validZip, expectedHex: validHex, installedApp: installed)
        defer { try? fm.removeItem(at: staged.stageDir) }
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: staged.extractedApp)?.version, "2.1.0")

        // Wrong bundle ID archive must be rejected
        let wrongIDApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("archive-test/WrongIDSrc/TailRemote.app", isDirectory: true),
            version: "2.1.0",
            bundleID: "com.example.imposter",
            adHocSign: true
        )
        let wrongIDZip = fixtureRoot.appendingPathComponent("archive-test/wrong-id.zip")
        try zipDirectory(wrongIDApp, to: wrongIDZip)
        let wrongIDHex = try sha256Hex(of: wrongIDZip)
        XCTAssertThrowsError(try AppUpdater.verifyAndStageUpdate(zipURL: wrongIDZip, expectedHex: wrongIDHex, installedApp: installed))

        // Symlinked .app inside archive must be rejected
        let symlinkSrcDir = fixtureRoot.appendingPathComponent("archive-test/SymlinkSrc", isDirectory: true)
        try fm.createDirectory(at: symlinkSrcDir, withIntermediateDirectories: true)
        let symlinkedApp = symlinkSrcDir.appendingPathComponent("TailRemote.app")
        try fm.createSymbolicLink(at: symlinkedApp, withDestinationURL: validApp)
        let symlinkZip = fixtureRoot.appendingPathComponent("archive-test/symlink.zip")
        let zipProc = Process()
        zipProc.executableURL = URL(fileURLWithPath: "/usr/bin/zip")
        zipProc.currentDirectoryURL = symlinkSrcDir
        zipProc.arguments = ["-y", symlinkZip.path, "TailRemote.app"]
        try zipProc.run()
        zipProc.waitUntilExit()
        XCTAssertEqual(zipProc.terminationStatus, 0, "Expected zip -y to preserve symlink entry")
        let symlinkHex = try sha256Hex(of: symlinkZip)
        XCTAssertThrowsError(try AppUpdater.verifyAndStageUpdate(zipURL: symlinkZip, expectedHex: symlinkHex, installedApp: installed))
    }
}
