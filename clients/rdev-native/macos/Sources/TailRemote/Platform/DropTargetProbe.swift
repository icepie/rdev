import AppKit
import ApplicationServices
import Carbon
import CoreGraphics
import Foundation

struct DropTargetResult: Sendable, Equatable {
    let kind: String   // "folder" | "desktop" | "app" | "downloads"
    let label: String
    let path: String?
    let pasteShortcut: String

    init(kind: String, label: String, path: String? = nil, pasteShortcut: String = "⌘V") {
        self.kind = kind
        self.label = label
        self.path = path
        self.pasteShortcut = pasteShortcut
    }

    var jsonObject: [String: Any] {
        var obj: [String: Any] = [
            "kind": kind,
            "label": label,
            "pasteShortcut": pasteShortcut,
        ]
        if let path {
            obj["path"] = path
        }
        return obj
    }
}

/// Lightweight, non-blocking macOS drop-target detector and auto-paste dispatcher.
@MainActor
final class DropTargetProbe {
    private var finderCache: [(windowNumber: Int, path: String?, expiresAt: TimeInterval)] = []
    private static let finderCacheTTL: TimeInterval = 2.5
    private nonisolated static let ignoredOwners: Set<String> = [
        "Window Server",
        "Dock",
        "Control Center",
        "Notification Center",
        "SystemUIServer",
        "Spotlight",
    ]
    private nonisolated static let ignoredBundleIDs: Set<String> = [
        "com.apple.dock",
        "com.apple.controlcenter",
        "com.apple.notificationcenterui",
        "com.apple.systemuiserver",
        "com.apple.Spotlight",
    ]

    /// Maps normalized `(x, y)` in `[0, 1]` on `displayID` to global CG screen coordinates.
    nonisolated static func screenPoint(normX: Double, normY: Double, displayID: CGDirectDisplayID) -> CGPoint {
        let bounds = CGDisplayBounds(displayID)
        guard bounds.width > 0, bounds.height > 0 else { return .zero }
        let cx = max(0.0, min(1.0, normX))
        let cy = max(0.0, min(1.0, normY))
        return CGPoint(
            x: bounds.origin.x + cx * bounds.width,
            y: bounds.origin.y + cy * bounds.height
        )
    }

    /// Parses a `file://` URL string (handling percent-encoding, spaces, and Unicode/CJK)
    /// and returns a canonical local URL if it points to an existing, writable directory.
    nonisolated static func parseLocalDirectoryURL(_ raw: String, rejectPackages: Bool = false) -> URL? {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        guard let url = URL(string: trimmed) else { return nil }
        return validateLocalDirectoryURL(url, rejectPackages: rejectPackages)
    }

    /// Parses an Accessibility attribute value (`URL`/`NSURL` or `String`) into a writable local directory URL.
    nonisolated static func parseLocalDirectoryURL(attributeValue: Any?, rejectPackages: Bool = false) -> URL? {
        if let url = attributeValue as? URL {
            return validateLocalDirectoryURL(url, rejectPackages: rejectPackages)
        }
        if let str = attributeValue as? String {
            return parseLocalDirectoryURL(str, rejectPackages: rejectPackages)
        }
        return nil
    }

    private nonisolated static func validateLocalDirectoryURL(_ url: URL, rejectPackages: Bool) -> URL? {
        guard url.isFileURL else { return nil }
        if let host = url.host, !host.isEmpty, host.lowercased() != "localhost" {
            return nil
        }
        let rawPath = url.path
        guard !rawPath.isEmpty, rawPath.hasPrefix("/") else { return nil }
        let canonical = URL(fileURLWithPath: rawPath).resolvingSymlinksInPath().standardizedFileURL
        var isDir: ObjCBool = false
        guard FileManager.default.fileExists(atPath: canonical.path, isDirectory: &isDir),
              isDir.boolValue,
              FileManager.default.isWritableFile(atPath: canonical.path) else {
            return nil
        }
        if rejectPackages,
           (try? canonical.resourceValues(forKeys: [.isPackageKey]))?.isPackage == true {
            return nil
        }
        return canonical
    }

    private nonisolated static func folderResult(for url: URL) -> DropTargetResult {
        let label = url.lastPathComponent.isEmpty ? "Finder" : url.lastPathComponent
        return DropTargetResult(kind: "folder", label: label, path: url.path)
    }

    /// Probes the on-screen window under normalized `(x, y)` on `displayID`.
    func probe(normX: Double, normY: Double, displayID: CGDirectDisplayID) async -> DropTargetResult {
        let point = Self.screenPoint(normX: normX, normY: normY, displayID: displayID)
        if let axResult = await probeViaAccessibility(at: point) {
            return axResult
        }
        return await probeViaCGWindowList(at: point)
    }

    private nonisolated static let axMessagingTimeoutSeconds: Float = 0.15

    private enum AXProbeOutcome: Sendable {
        case resolved(DropTargetResult)
        case finderNeedsAppleScriptFallback(windowNumber: Int, bounds: CGRect)
        case fallbackToCGWindowList
    }

    private func probeViaAccessibility(at point: CGPoint) async -> DropTargetResult? {
        guard AXIsProcessTrusted() else { return nil }
        let outcome = await Task.detached(priority: .userInitiated) {
            Self.probeAccessibilitySync(at: point)
        }.value

        switch outcome {
        case .resolved(let result):
            return result
        case .finderNeedsAppleScriptFallback(let windowNumber, let bounds):
            if windowNumber != 0,
               let folderPath = await resolveFinderFolder(windowNumber: windowNumber, bounds: bounds),
               let dirURL = Self.validateLocalDirectoryURL(URL(fileURLWithPath: folderPath), rejectPackages: false) {
                return Self.folderResult(for: dirURL)
            }
            return DropTargetResult(kind: "downloads", label: "Downloads")
        case .fallbackToCGWindowList:
            return nil
        }
    }

    private nonisolated static func probeAccessibilitySync(at point: CGPoint) -> AXProbeOutcome {
        let systemWide = AXUIElementCreateSystemWide()
        AXUIElementSetMessagingTimeout(systemWide, axMessagingTimeoutSeconds)
        var hitElement: AXUIElement?
        let err = AXUIElementCopyElementAtPosition(systemWide, Float(point.x), Float(point.y), &hitElement)
        guard err == .success, let element = hitElement else { return .fallbackToCGWindowList }
        AXUIElementSetMessagingTimeout(element, axMessagingTimeoutSeconds)

        var pid: pid_t = 0
        guard AXUIElementGetPid(element, &pid) == .success, pid > 0 else { return .fallbackToCGWindowList }
        if pid == getpid() { return .fallbackToCGWindowList }

        let runningApp = NSRunningApplication(processIdentifier: pid)
        let bundleID = runningApp?.bundleIdentifier ?? ""
        let appName = runningApp?.localizedName?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        if ignoredOwners.contains(appName) || ignoredBundleIDs.contains(bundleID) {
            return .fallbackToCGWindowList
        }

        if bundleID == "com.apple.finder" || appName == "Finder" {
            return resolveFinderAccessibilityTargetSync(element: element, at: point)
        }

        let label = !appName.isEmpty ? appName : bundleID
        guard !label.isEmpty else { return .fallbackToCGWindowList }
        return .resolved(DropTargetResult(kind: "app", label: label))
    }

    private nonisolated static func resolveFinderAccessibilityTargetSync(element: AXUIElement, at point: CGPoint) -> AXProbeOutcome {
        // 1. Check if the hovered Finder item (or parent up to 2 hops) is a writable local directory.
        var cursor: AXUIElement? = element
        for _ in 0...2 {
            guard let cur = cursor else { break }
            let role = axStringAttribute(cur, kAXRoleAttribute)
            if role == kAXWindowRole || role == kAXApplicationRole {
                break
            }
            if let urlValue = axAttribute(cur, kAXURLAttribute),
               let dirURL = parseLocalDirectoryURL(attributeValue: urlValue, rejectPackages: true) {
                return .resolved(folderResult(for: dirURL))
            }
            cursor = axElementAttribute(cur, kAXParentAttribute)
        }

        // 2. Inspect enclosing Finder AXWindow.
        guard let axWindow = enclosingWindow(for: element) else {
            if isFinderDesktopSurface(element: element, window: nil),
               topFinderWindowInCGList(at: point) == nil {
                return .resolved(DropTargetResult(kind: "desktop", label: "Desktop"))
            }
            return .fallbackToCGWindowList
        }

        // 3. Read AXDocument from the active Finder window/tab.
        if let docValue = axAttribute(axWindow, kAXDocumentAttribute),
           let dirURL = parseLocalDirectoryURL(attributeValue: docValue) {
            return .resolved(folderResult(for: dirURL))
        }

        // 4. Distinguish Finder's desktop surface from a special Finder window with nil AXDocument.
        let cgWin = topFinderWindowInCGList(at: point)
        if cgWin == nil {
            if isFinderDesktopSurface(element: element, window: axWindow) {
                return .resolved(DropTargetResult(kind: "desktop", label: "Desktop"))
            }
            return .fallbackToCGWindowList
        }
        return .finderNeedsAppleScriptFallback(windowNumber: cgWin!.windowNumber, bounds: cgWin!.bounds)
    }

    private func probeViaCGWindowList(at point: CGPoint) async -> DropTargetResult {
        guard let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] else {
            return DropTargetResult(kind: "downloads", label: "Downloads")
        }

        let myPID = getpid()
        for info in list {
            if (info[kCGWindowOwnerPID as String] as? Int32) == myPID { continue }
            if (info[kCGWindowLayer as String] as? Int) != 0 { continue }
            if ((info[kCGWindowAlpha as String] as? Double) ?? 1.0) <= 0.01 { continue }

            guard let boundsDict = info[kCGWindowBounds as String] as? NSDictionary,
                  let rect = CGRect(dictionaryRepresentation: boundsDict),
                  rect.width >= 2, rect.height >= 2,
                  rect.contains(point) else {
                continue
            }

            let owner = (info[kCGWindowOwnerName as String] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            if owner.isEmpty || Self.ignoredOwners.contains(owner) { continue }

            if owner == "Finder" {
                let windowNumber = (info[kCGWindowNumber as String] as? Int) ?? 0
                if windowNumber != 0,
                   let folderPath = await resolveFinderFolder(windowNumber: windowNumber, bounds: rect),
                   let dirURL = Self.validateLocalDirectoryURL(URL(fileURLWithPath: folderPath), rejectPackages: false) {
                    return Self.folderResult(for: dirURL)
                }
                return DropTargetResult(kind: "downloads", label: "Downloads")
            }

            return DropTargetResult(kind: "app", label: owner)
        }

        return DropTargetResult(kind: "desktop", label: "Desktop")
    }

    private nonisolated static func topFinderWindowInCGList(at point: CGPoint) -> (windowNumber: Int, bounds: CGRect)? {
        guard let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] else {
            return nil
        }
        let myPID = getpid()
        for info in list {
            if (info[kCGWindowOwnerPID as String] as? Int32) == myPID { continue }
            if (info[kCGWindowLayer as String] as? Int) != 0 { continue }
            if ((info[kCGWindowAlpha as String] as? Double) ?? 1.0) <= 0.01 { continue }
            guard let boundsDict = info[kCGWindowBounds as String] as? NSDictionary,
                  let rect = CGRect(dictionaryRepresentation: boundsDict),
                  rect.width >= 2, rect.height >= 2,
                  rect.contains(point) else {
                continue
            }
            let owner = (info[kCGWindowOwnerName as String] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            if owner.isEmpty || Self.ignoredOwners.contains(owner) { continue }
            if owner == "Finder" {
                let windowNumber = (info[kCGWindowNumber as String] as? Int) ?? 0
                return (windowNumber, rect)
            }
            return nil
        }
        return nil
    }

    private nonisolated static func axAttribute(_ element: AXUIElement, _ attribute: String) -> Any? {
        AXUIElementSetMessagingTimeout(element, axMessagingTimeoutSeconds)
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, attribute as CFString, &value) == .success else {
            return nil
        }
        return value
    }

    private nonisolated static func axStringAttribute(_ element: AXUIElement, _ attribute: String) -> String? {
        axAttribute(element, attribute) as? String
    }

    private nonisolated static func axElementAttribute(_ element: AXUIElement, _ attribute: String) -> AXUIElement? {
        guard let raw = axAttribute(element, attribute) else { return nil }
        let cfObj = raw as CFTypeRef
        guard CFGetTypeID(cfObj) == AXUIElementGetTypeID() else { return nil }
        let child = unsafeBitCast(cfObj, to: AXUIElement.self)
        AXUIElementSetMessagingTimeout(child, axMessagingTimeoutSeconds)
        return child
    }

    private nonisolated static func enclosingWindow(for element: AXUIElement) -> AXUIElement? {
        if axStringAttribute(element, kAXRoleAttribute) == kAXWindowRole {
            return element
        }
        if let win = axElementAttribute(element, kAXWindowAttribute) {
            return win
        }
        var current = axElementAttribute(element, kAXParentAttribute)
        for _ in 0..<16 {
            guard let cur = current else { break }
            if axStringAttribute(cur, kAXRoleAttribute) == kAXWindowRole {
                return cur
            }
            current = axElementAttribute(cur, kAXParentAttribute)
        }
        return nil
    }

    private nonisolated static func isFinderDesktopSurface(element: AXUIElement, window: AXUIElement?) -> Bool {
        if let window,
           let subrole = axStringAttribute(window, kAXSubroleAttribute),
           subrole == "AXDesktop" {
            return true
        }
        var cursor: AXUIElement? = element
        for _ in 0..<6 {
            guard let cur = cursor else { break }
            let role = axStringAttribute(cur, kAXRoleAttribute)
            if role == kAXWindowRole || role == kAXApplicationRole { break }
            if role == kAXScrollAreaRole,
               axStringAttribute(cur, kAXDescriptionAttribute)?.lowercased() == "desktop" {
                return true
            }
            cursor = axElementAttribute(cur, kAXParentAttribute)
        }
        return false
    }

    private func resolveFinderFolder(windowNumber: Int, bounds: CGRect) async -> String? {
        let now = CFAbsoluteTimeGetCurrent()
        if let hit = finderCache.first(where: { $0.windowNumber == windowNumber && $0.expiresAt > now }) {
            return hit.path
        }

        let resolved = await Task.detached(priority: .userInitiated) {
            Self.queryFinderPathViaAppleScript(windowNumber: windowNumber, bounds: bounds)
        }.value

        let expiry = CFAbsoluteTimeGetCurrent() + Self.finderCacheTTL
        finderCache.removeAll { $0.windowNumber == windowNumber || $0.expiresAt <= now }
        if finderCache.count >= 64 { finderCache.removeFirst() }
        finderCache.append((windowNumber, resolved, expiry))
        return resolved
    }

    nonisolated private static func queryFinderPathViaAppleScript(windowNumber: Int, bounds: CGRect) -> String? {
        let script = """
        on run argv
        if (count of argv) < 5 then return ""
        set targetID to (item 1 of argv) as integer
        set tLeft to (item 2 of argv) as integer
        set tTop to (item 3 of argv) as integer
        set tRight to (item 4 of argv) as integer
        set tBottom to (item 5 of argv) as integer
        tell application "Finder"
        if (count of Finder windows) is 0 then return ""
        repeat with w in Finder windows
        try
        if (id of w) is targetID then return POSIX path of (target of w as alias)
        end try
        end repeat
        repeat with w in Finder windows
        try
        set b to bounds of w
        if ((item 1 of b) - tLeft) >= -2 and ((item 1 of b) - tLeft) <= 2 and ((item 2 of b) - tTop) >= -2 and ((item 2 of b) - tTop) <= 2 and ((item 3 of b) - tRight) >= -2 and ((item 3 of b) - tRight) <= 2 and ((item 4 of b) - tBottom) >= -2 and ((item 4 of b) - tBottom) <= 2 then return POSIX path of (target of w as alias)
        end try
        end repeat
        end tell
        return ""
        end run
        """
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
        proc.arguments = [
            "-e", script, "--",
            String(windowNumber),
            String(Int(bounds.minX.rounded())),
            String(Int(bounds.minY.rounded())),
            String(Int(bounds.maxX.rounded())),
            String(Int(bounds.maxY.rounded())),
        ]
        let outPipe = Pipe()
        proc.standardOutput = outPipe
        proc.standardError = FileHandle.nullDevice

        let done = DispatchSemaphore(value: 0)
        proc.terminationHandler = { _ in done.signal() }
        do {
            try proc.run()
        } catch {
            return nil
        }

        if done.wait(timeout: .now() + .milliseconds(600)) == .timedOut {
            proc.terminate()
            return nil
        }
        guard proc.terminationStatus == 0 else { return nil }
        let data = outPipe.fileHandleForReading.readDataToEndOfFile()
        guard let raw = String(data: data, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines),
              !raw.isEmpty else {
            return nil
        }
        return raw.hasSuffix("/") && raw.count > 1 ? String(raw.dropLast()) : raw
    }

    private nonisolated static func targetPIDAt(point: CGPoint) -> pid_t? {
        let myPID = getpid()
        if AXIsProcessTrusted() {
            let systemWide = AXUIElementCreateSystemWide()
            AXUIElementSetMessagingTimeout(systemWide, axMessagingTimeoutSeconds)
            var hit: AXUIElement?
            if AXUIElementCopyElementAtPosition(systemWide, Float(point.x), Float(point.y), &hit) == .success,
               let el = hit {
                AXUIElementSetMessagingTimeout(el, axMessagingTimeoutSeconds)
                var pid: pid_t = 0
                if AXUIElementGetPid(el, &pid) == .success, pid > 0, pid != myPID {
                    let app = NSRunningApplication(processIdentifier: pid)
                    let name = app?.localizedName?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                    let bid = app?.bundleIdentifier ?? ""
                    if !ignoredOwners.contains(name) && !ignoredBundleIDs.contains(bid) {
                        return pid
                    }
                }
            }
        }
        guard let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] else {
            return nil
        }
        for info in list {
            guard let pid = info[kCGWindowOwnerPID as String] as? Int32, pid > 0, pid != myPID else { continue }
            if (info[kCGWindowLayer as String] as? Int) != 0 { continue }
            if ((info[kCGWindowAlpha as String] as? Double) ?? 1.0) <= 0.01 { continue }
            guard let boundsDict = info[kCGWindowBounds as String] as? NSDictionary,
                  let rect = CGRect(dictionaryRepresentation: boundsDict),
                  rect.width >= 2, rect.height >= 2,
                  rect.contains(point) else {
                continue
            }
            let owner = (info[kCGWindowOwnerName as String] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            if owner.isEmpty || ignoredOwners.contains(owner) { continue }
            return pid
        }
        return nil
    }

    static func performPasteWithActivationCheck(
        targetPID: pid_t?,
        activate: (pid_t) -> Void,
        postClick: () -> Bool,
        frontmostPID: () -> pid_t?,
        postPasteShortcut: () async -> Bool,
        timeoutSeconds: TimeInterval = 0.20,
        initialSettleMs: Int = 50,
        pollIntervalMs: Int = 15
    ) async -> Bool {
        guard let targetPID else { return false }
        guard postClick() else { return false }
        if frontmostPID() != targetPID {
            activate(targetPID)
        }

        let deadline = CFAbsoluteTimeGetCurrent() + timeoutSeconds
        if initialSettleMs > 0 {
            try? await Task.sleep(for: .milliseconds(initialSettleMs))
        }
        while frontmostPID() != targetPID, CFAbsoluteTimeGetCurrent() < deadline {
            try? await Task.sleep(for: .milliseconds(pollIntervalMs))
        }
        guard frontmostPID() == targetPID else {
            return false
        }
        return await postPasteShortcut()
    }

    static func postCommandVPasteEvents(
        makeKeyEvent: (CGKeyCode, Bool) -> CGEvent?,
        post: (CGEvent) -> Void,
        keyHoldMs: Int = 8
    ) async -> Bool {
        let cmdKey = CGKeyCode(kVK_Command)
        let vKey = CGKeyCode(kVK_ANSI_V)
        guard let cmdDown = makeKeyEvent(cmdKey, true),
              let keyDown = makeKeyEvent(vKey, true),
              let keyUp = makeKeyEvent(vKey, false),
              let cmdUp = makeKeyEvent(cmdKey, false) else {
            return false
        }
        cmdDown.type = .flagsChanged
        cmdDown.flags = .maskCommand
        keyDown.flags = .maskCommand
        keyUp.flags = .maskCommand
        cmdUp.type = .flagsChanged
        cmdUp.flags = []

        post(cmdDown)
        post(keyDown)
        if keyHoldMs > 0 {
            try? await Task.sleep(for: .milliseconds(keyHoldMs))
        }
        post(keyUp)
        post(cmdUp)
        return true
    }

    /// Clicks at `(normX, normY)` to focus the target app window and sends `⌘V`.
    /// Returns `true` if events were posted, `false` if permission is unavailable or target activation fails.
    func pasteAt(normX: Double, normY: Double, displayID: CGDirectDisplayID) async -> Bool {
        guard CGPreflightPostEventAccess() else { return false }
        let point = Self.screenPoint(normX: normX, normY: normY, displayID: displayID)
        let targetPID = await Task.detached(priority: .userInitiated) {
            Self.targetPIDAt(point: point)
        }.value

        let source = CGEventSource(stateID: .privateState) ?? CGEventSource(stateID: .hidSystemState)
        return await Self.performPasteWithActivationCheck(
            targetPID: targetPID,
            activate: { pid in
                NSRunningApplication(processIdentifier: pid)?.activate()
            },
            postClick: {
                guard let move = CGEvent(mouseEventSource: source, mouseType: .mouseMoved, mouseCursorPosition: point, mouseButton: .left),
                      let down = CGEvent(mouseEventSource: source, mouseType: .leftMouseDown, mouseCursorPosition: point, mouseButton: .left),
                      let up = CGEvent(mouseEventSource: source, mouseType: .leftMouseUp, mouseCursorPosition: point, mouseButton: .left) else {
                    return false
                }
                move.post(tap: .cghidEventTap)
                down.post(tap: .cghidEventTap)
                up.post(tap: .cghidEventTap)
                return true
            },
            frontmostPID: {
                NSWorkspace.shared.frontmostApplication?.processIdentifier
            },
            postPasteShortcut: {
                await Self.postCommandVPasteEvents(
                    makeKeyEvent: { key, down in
                        CGEvent(keyboardEventSource: source, virtualKey: key, keyDown: down)
                    },
                    post: { event in
                        event.post(tap: .cghidEventTap)
                    }
                )
            }
        )
    }
}
