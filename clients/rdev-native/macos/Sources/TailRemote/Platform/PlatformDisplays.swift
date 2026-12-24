import AppKit
import ColorSync
import VirtualDisplay

@MainActor
final class PlatformDisplays {
    private struct VirtualSpec {
        let width: Int
        let height: Int
        let hiDPI: Bool
        let refreshRate: Double

        var dictionary: [String: Any] {
            var dict: [String: Any] = ["width": width, "height": height, "hiDPI": hiDPI]
            if refreshRate > 60.0 {
                dict["refreshRate"] = refreshRate
            }
            return dict
        }

        init(width: Int, height: Int, hiDPI: Bool, refreshRate: Double = 60.0) {
            self.width = width
            self.height = height
            self.hiDPI = hiDPI
            self.refreshRate = PlatformDisplays.resolvedVirtualRefreshRate(refreshRate)
        }

        init?(dictionary dict: [String: Any]) {
            guard let w = JSONObject.int(dict, "width"),
                  let h = JSONObject.int(dict, "height"),
                  let d = JSONObject.bool(dict, "hiDPI") else { return nil }
            width = w
            height = h
            hiDPI = d
            refreshRate = PlatformDisplays.resolvedVirtualRefreshRate(JSONObject.double(dict, "refreshRate"))
        }
    }

    private struct Settings {
        var virtualDisplay: VirtualSpec?
        var originalModes: [String: PlatformDisplayMode]?
        var appliedModes: [String: PlatformDisplayMode]?

        init() {}

        init(dictionary dict: [String: Any]) {
            if let v = dict["virtualDisplay"] as? [String: Any] {
                virtualDisplay = VirtualSpec(dictionary: v)
            }
            if let orig = dict["originalModes"] as? [String: Any] {
                var map: [String: PlatformDisplayMode] = [:]
                for (k, v) in orig {
                    if let obj = v as? [String: Any], let m = PlatformDisplayMode(dictionary: obj) { map[k] = m }
                }
                originalModes = map
            }
            if let applied = dict["appliedModes"] as? [String: Any] {
                var map: [String: PlatformDisplayMode] = [:]
                for (k, v) in applied {
                    if let obj = v as? [String: Any], let m = PlatformDisplayMode(dictionary: obj) { map[k] = m }
                }
                appliedModes = map
            }
        }
    }

    private let file: URL
    private var monitor: TVVirtualMonitor?
    private var configuringVirtual = false
    private var settings = Settings()
    var virtualDisplayIDProvider: (() -> CGDirectDisplayID?)?
    var displayModeProvider: ((CGDirectDisplayID) -> PlatformDisplayMode?)?
    var applyVirtualHook: ((Int, Int, Bool, Double) async throws -> Double)?
    var removeVirtualHook: (() -> Void)?

    private var activeVirtualDisplayID: CGDirectDisplayID? {
        virtualDisplayIDProvider?() ?? monitor?.displayID
    }

    private func currentMode(for id: CGDirectDisplayID) -> PlatformDisplayMode? {
        displayModeProvider?(id) ?? CGDisplayCopyDisplayMode(id).map(PlatformDisplayMode.init)
    }

    private func applyVirtual(_ spec: VirtualSpec) async throws -> Double {
        guard !configuringVirtual else {
            throw PlatformError("A virtual display change is in progress.", status: 409)
        }
        configuringVirtual = true
        defer { configuringVirtual = false }
        if let hook = applyVirtualHook {
            return try await hook(spec.width, spec.height, spec.hiDPI, spec.refreshRate)
        } else {
            return try await apply(spec)
        }
    }

    init(settingsURL: URL? = nil) {
        let support = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        file = settingsURL ?? support.appending(path: "TailRemote/settings.json")
    }

    @inline(never)
    private func loadSavedVirtualSpec() throws -> VirtualSpec? {
        guard FileManager.default.fileExists(atPath: file.path) else { return nil }
        let dict = try JSONObject.decode(Data(contentsOf: file))
        settings = Settings(dictionary: dict)
        return settings.virtualDisplay
    }

    static func normalizedVirtualLogicalSize(width: Int, height: Int, hiDPI: Bool) -> (width: Int, height: Int)? {
        let limit = hiDPI ? 4096 : 8192
        guard (1...limit).contains(width), (1...limit).contains(height) else { return nil }
        let minWidth = 640
        let minHeight = 600
        if width >= minWidth && height >= minHeight {
            return (width, height)
        }
        let scale = max(Double(minWidth) / Double(width), Double(minHeight) / Double(height))
        let scaledW = max(minWidth, Int((Double(width) * scale / 2.0).rounded()) * 2)
        let scaledH = max(minHeight, Int((Double(height) * scale / 2.0).rounded()) * 2)
        guard scaledW <= limit, scaledH <= limit else { return nil }
        return (scaledW, scaledH)
    }

    static func validatedVirtualLogicalSize(width: Int, height: Int, hiDPI: Bool) throws -> (width: Int, height: Int) {
        let limit = hiDPI ? 4096 : 8192
        guard let normalized = normalizedVirtualLogicalSize(width: width, height: height, hiDPI: hiDPI) else {
            throw PlatformError("Display dimensions must be between 1 and \(limit) pixels per side.", status: 400)
        }
        return normalized
    }

    nonisolated static func resolvedVirtualRefreshRate(_ requested: Double?) -> Double {
        guard let requested, requested.isFinite, requested > 60.0 else {
            return 60.0
        }
        return 120.0
    }

    nonisolated static func configureVirtualMonitor(
        width: Int,
        height: Int,
        hiDPI: Bool,
        refreshRate: Double,
        apply: (Int, Int, Bool, Double) -> Bool
    ) throws -> Double {
        let targetRate = resolvedVirtualRefreshRate(refreshRate)
        if apply(width, height, hiDPI, targetRate) {
            return targetRate
        }
        if targetRate > 60.0, apply(width, height, hiDPI, 60.0) {
            return 60.0
        }
        throw PlatformError("macOS could not activate the requested virtual display mode.")
    }

    func restoreVirtual() async throws {
        if let saved = try loadSavedVirtualSpec() {
            let normalized = Self.normalizedVirtualLogicalSize(width: saved.width, height: saved.height, hiDPI: saved.hiDPI)
            let spec = normalized.map {
                VirtualSpec(width: $0.width, height: $0.height, hiDPI: saved.hiDPI, refreshRate: saved.refreshRate)
            } ?? saved
            _ = try await applyVirtual(spec)
        }
    }

    func setVirtual(width: Int, height: Int, hiDPI: Bool, refreshRate: Double? = nil) async throws {
        let normalized = try Self.validatedVirtualLogicalSize(width: width, height: height, hiDPI: hiDPI)
        let targetRate = Self.resolvedVirtualRefreshRate(refreshRate)
        let spec = VirtualSpec(width: normalized.width, height: normalized.height, hiDPI: hiDPI, refreshRate: targetRate)
        let appliedRate = try await applyVirtual(spec)
        let effectiveSpec = VirtualSpec(width: normalized.width, height: normalized.height, hiDPI: hiDPI, refreshRate: appliedRate)
        var next = settings
        next.virtualDisplay = effectiveSpec
        next.originalModes?["virtual"] = nil
        next.appliedModes?["virtual"] = nil
        try save(next)
    }

    func removeVirtual() throws {
        guard !configuringVirtual else { throw PlatformError("A virtual display change is in progress.", status: 409) }
        var next = settings
        next.virtualDisplay = nil
        next.originalModes?["virtual"] = nil
        next.appliedModes?["virtual"] = nil
        try save(next)
        removeVirtualHook?()
        monitor = nil
    }

    @inline(never)
    private func prepareVirtualApply(_ spec: VirtualSpec) throws -> (
        display: TVVirtualMonitor,
        bounds: [CGDirectDisplayID: CGRect],
        savedModes: [CGDirectDisplayID: CGDisplayMode],
        origin: CGPoint,
        appliedRefreshRate: Double
    ) {
        let limit = spec.hiDPI ? 4096 : 8192
        guard (1...limit).contains(spec.width), (1...limit).contains(spec.height) else {
            throw PlatformError("Display dimensions must be between 1 and \(limit) pixels per side.")
        }
        let desktop = enumeratedDisplayIDs().filter { $0 != monitor?.displayID }
        var bounds: [CGDirectDisplayID: CGRect] = [:]
        var savedModes: [CGDirectDisplayID: CGDisplayMode] = [:]
        var rightEdge: CGFloat = 0
        for pid in desktop {
            let rect = CGDisplayBounds(pid)
            bounds[pid] = rect
            if rect.maxX > rightEdge { rightEdge = rect.maxX }
            if let m = CGDisplayCopyDisplayMode(pid) { savedModes[pid] = m }
        }
        let origin = monitor.map { CGDisplayBounds($0.displayID).origin } ?? CGPoint(x: rightEdge, y: 0)
        guard let display = monitor ?? TVVirtualMonitor(name: "TailRemote Display") else {
            throw PlatformError("macOS could not activate the requested virtual display mode.")
        }
        let appliedRefreshRate = try Self.configureVirtualMonitor(
            width: spec.width,
            height: spec.height,
            hiDPI: spec.hiDPI,
            refreshRate: spec.refreshRate
        ) { width, height, hiDPI, rate in
            display.configure(width: UInt(width), height: UInt(height), hiDPI: hiDPI, refreshRate: CGFloat(rate))
        }
        return (display, bounds, savedModes, origin, appliedRefreshRate)
    }

    @inline(never)
    private func extendDisplay(_ id: CGDirectDisplayID, origin: CGPoint, bounds: [CGDirectDisplayID: CGRect]) throws {
        var config: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&config) == .success else { throw PlatformError("Cannot configure displays.") }
        for other in onlineDisplays() where CGDisplayMirrorsDisplay(other) == id {
            CGConfigureDisplayMirrorOfDisplay(config, other, kCGNullDirectDisplay)
            if let position = bounds[other]?.origin {
                CGConfigureDisplayOrigin(config, other, Int32(position.x), Int32(position.y))
            }
        }
        CGConfigureDisplayMirrorOfDisplay(config, id, kCGNullDirectDisplay)
        CGConfigureDisplayOrigin(config, id, Int32(origin.x), Int32(origin.y))
        guard CGCompleteDisplayConfiguration(config, .forSession) == .success else {
            throw PlatformError("Could not extend the desktop onto the virtual display.")
        }
    }

    @inline(never)
    private func restoreSavedModes(_ savedModes: [CGDirectDisplayID: CGDisplayMode]) {
        for (pid, savedMode) in savedModes {
            if let current = CGDisplayCopyDisplayMode(pid),
               current.ioDisplayModeID != savedMode.ioDisplayModeID {
                _ = CGDisplaySetDisplayMode(pid, savedMode, nil)
            }
        }
    }

    private func apply(_ spec: VirtualSpec) async throws -> Double {
        let prepared = try prepareVirtualApply(spec)
        let display = prepared.display
        let id = display.displayID
        let effectiveSpec = VirtualSpec(
            width: spec.width,
            height: spec.height,
            hiDPI: spec.hiDPI,
            refreshRate: prepared.appliedRefreshRate
        )
        try extendDisplay(id, origin: prepared.origin, bounds: prepared.bounds)
        var mode = try await publishedMode(for: effectiveSpec, on: id)
        if CGDisplayIsInMirrorSet(id) != 0 { try extendDisplay(id, origin: prepared.origin, bounds: prepared.bounds) }
        if CGDisplayCopyDisplayMode(id)?.ioDisplayModeID != mode.ioDisplayModeID {
            var lastResult: CGError = .success
            for attempt in 0..<5 {
                if attempt > 0 {
                    try await Task.sleep(nanoseconds: 100_000_000)
                    if CGDisplayIsInMirrorSet(id) != 0 { try extendDisplay(id, origin: prepared.origin, bounds: prepared.bounds) }
                    mode = try await publishedMode(for: effectiveSpec, on: id)
                    if CGDisplayCopyDisplayMode(id)?.ioDisplayModeID == mode.ioDisplayModeID {
                        lastResult = .success
                        break
                    }
                }
                lastResult = CGDisplaySetDisplayMode(id, mode, nil)
                if lastResult == .success { break }
            }
            guard lastResult == .success else {
                throw PlatformError("macOS could not activate the requested virtual display mode.")
            }
        }
        if CGDisplayIsInMirrorSet(id) != 0 { try extendDisplay(id, origin: prepared.origin, bounds: prepared.bounds) }
        restoreSavedModes(prepared.savedModes)
        monitor = display
        return prepared.appliedRefreshRate
    }

    private func activeDisplays() -> [CGDirectDisplayID] {
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(0, nil, &count) == .success, count > 0 else { return [] }
        var ids = [CGDirectDisplayID](repeating: 0, count: Int(count))
        guard CGGetActiveDisplayList(count, &ids, &count) == .success else { return [] }
        return Array(ids.prefix(Int(count)))
    }

    private func onlineDisplays() -> [CGDirectDisplayID] {
        var count: UInt32 = 0
        guard CGGetOnlineDisplayList(0, nil, &count) == .success else { return [] }
        var ids = [CGDirectDisplayID](repeating: 0, count: Int(count))
        guard CGGetOnlineDisplayList(count, &ids, &count) == .success else { return [] }
        return Array(ids.prefix(Int(count)))
    }

    private func enumeratedDisplayIDs() -> [CGDirectDisplayID] {
        var ids: [CGDirectDisplayID] = []
        var seen: Set<CGDirectDisplayID> = []
        for id in activeDisplays() where CGDisplayMirrorsDisplay(id) == kCGNullDirectDisplay {
            if seen.insert(id).inserted {
                ids.append(id)
            }
        }
        if ids.isEmpty {
            for id in NSScreen.screens.compactMap(\.platformDisplayID) where seen.insert(id).inserted {
                ids.append(id)
            }
        }
        let mainID = CGMainDisplayID()
        if let mainIndex = ids.firstIndex(of: mainID), mainIndex > 0 {
            ids.remove(at: mainIndex)
            ids.insert(mainID, at: 0)
        }
        if let virtualID = activeVirtualDisplayID, !seen.contains(virtualID),
           onlineDisplays().contains(virtualID) || displayModeProvider?(virtualID) != nil {
            ids.append(virtualID)
        }
        return ids
    }

    private func publishedMode(for spec: VirtualSpec, on id: CGDirectDisplayID) async throws -> CGDisplayMode {
        let scale = spec.hiDPI ? 2 : 1
        func lookup(requireRateMatch: Bool) -> CGDisplayMode? {
            let matches = PlatformDisplayMode.available(on: id).filter {
                $0.width == spec.width && $0.height == spec.height &&
                $0.pixelWidth == spec.width * scale && $0.pixelHeight == spec.height * scale
            }
            let usable = matches.filter { $0.isUsableForDesktopGUI() }
            let pool = usable.isEmpty ? matches : usable
            if let exactRate = pool.first(where: { abs($0.refreshRate - spec.refreshRate) < 1.0 }) {
                return exactRate
            }
            if requireRateMatch {
                return spec.refreshRate <= 60.0 ? pool.first(where: { $0.refreshRate == 0 }) : nil
            }
            return pool.first
        }
        if let mode = lookup(requireRateMatch: true) { return mode }

        let (changes, continuation) = AsyncStream<Void>.makeStream(bufferingPolicy: .bufferingNewest(1))
        let observer = NotificationCenter.default.addObserver(forName: NSApplication.didChangeScreenParametersNotification,
                                                               object: nil, queue: .main) { _ in continuation.yield(()) }
        let timeout = Task {
            try? await Task.sleep(for: .seconds(3))
            continuation.finish()
        }
        defer {
            NotificationCenter.default.removeObserver(observer)
            timeout.cancel()
        }
        for await _ in changes {
            if let mode = lookup(requireRateMatch: true) { return mode }
        }
        if let mode = lookup(requireRateMatch: true) ?? lookup(requireRateMatch: false) { return mode }
        let available = PlatformDisplayMode.available(on: id).map { "\($0.width)×\($0.height)@\($0.pixelWidth)" }
        throw PlatformError("macOS did not publish \(spec.width) × \(spec.height) at \(scale)×. Available modes: \(available.joined(separator: ", ")).")
    }

    private func save(_ next: Settings) throws {
        var root = SettingsStore.readDictionary(from: file)
        root["virtualDisplay"] = next.virtualDisplay?.dictionary
        root["originalModes"] = next.originalModes?.mapValues(\.dictionary)
        root["appliedModes"] = next.appliedModes?.mapValues(\.dictionary)
        try SettingsStore.writeDictionary(root, to: file)
        settings = next
    }

    func stableID(_ id: CGDirectDisplayID) -> String {
        if id == activeVirtualDisplayID { return "virtual" }
        if onlineDisplays().contains(id),
           let uuid = CGDisplayCreateUUIDFromDisplayID(id)?.takeRetainedValue() {
            let s = (CFUUIDCreateString(nil, uuid) as String).lowercased()
            if s != "00000000-0000-0000-0000-000000000000" { return s }
        }
        return "display-\(id)"
    }

    func resolve(_ id: String) -> CGDirectDisplayID? {
        if id == "main" {
            let main = CGMainDisplayID()
            return main != kCGNullDirectDisplay ? main : enumeratedDisplayIDs().first
        }
        if id == "virtual" { return activeVirtualDisplayID }
        return enumeratedDisplayIDs().first { stableID($0) == id }
    }

    func match(_ id: CGDirectDisplayID, width: Int, height: Int, hiDPI: Bool, refreshRate: Double? = nil) async throws {
        let key = stableID(id)
        guard width > 0, height > 0 else { throw PlatformError("The display size must be positive.", status: 400) }
        if id == activeVirtualDisplayID {
            let normalized = try Self.validatedVirtualLogicalSize(width: width, height: height, hiDPI: hiDPI)
            guard let current = currentMode(for: id) else {
                throw PlatformError("This display is unavailable.", status: 404)
            }
            let scale = hiDPI ? 2 : 1
            let currentRate = Self.resolvedVirtualRefreshRate(current.refreshRate)
            let targetRate = refreshRate.map(Self.resolvedVirtualRefreshRate) ?? currentRate
            if (normalized.width, normalized.height) == (current.width, current.height),
               current.pixelWidth == current.width * scale && current.pixelHeight == current.height * scale,
               abs(currentRate - targetRate) < 0.1 { return }
            let spec = VirtualSpec(width: normalized.width, height: normalized.height, hiDPI: hiDPI, refreshRate: targetRate)
            _ = try await applyVirtual(spec)
            let next = recordingOriginal(current, applied: currentMode(for: id), for: key)
            try save(next)
            return
        }

        guard let current = CGDisplayCopyDisplayMode(id) else {
            throw PlatformError("This display is unavailable.", status: 404)
        }
        guard let target = PlatformDisplayMode.matching(on: id, current: current, width: width, height: height, hiDPI: hiDPI) else {
            throw PlatformError("Unsupported display mode", status: 422)
        }
        if target.ioDisplayModeID == current.ioDisplayModeID { return }
        // The physical change lasts for the login session, including restarts.
        try save(recordingOriginal(PlatformDisplayMode(current), applied: PlatformDisplayMode(target), for: key))
        try PlatformDisplayMode.set(target, on: id)
    }

    private func recordingOriginal(_ mode: PlatformDisplayMode, applied: PlatformDisplayMode? = nil, for key: String) -> Settings {
        var next = settings
        var originals = next.originalModes ?? [:]
        if originals[key] == nil { originals[key] = mode }
        next.originalModes = originals
        if let applied {
            var appliedMap = next.appliedModes ?? [:]
            appliedMap[key] = applied
            next.appliedModes = appliedMap
        }
        return next
    }

    func restorePhysicalModes() {
        guard let originals = settings.originalModes, !originals.isEmpty else { return }
        for key in originals.keys where key != "virtual" {
            guard let id = resolve(key), id != activeVirtualDisplayID,
                  let current = CGDisplayCopyDisplayMode(id),
                  let original = settings.originalModes?[key] else { continue }
            if let applied = settings.appliedModes?[key], !applied.matches(current) {
                var next = settings
                next.originalModes?[key] = nil
                next.appliedModes?[key] = nil
                try? save(next)
                continue
            }
            if !original.matches(current) {
                guard let target = original.restored(from: PlatformDisplayMode.available(on: id)) else { continue }
                guard (try? PlatformDisplayMode.set(target, on: id)) != nil else { continue }
            }
            var next = settings
            next.originalModes?[key] = nil
            next.appliedModes?[key] = nil
            try? save(next)
        }
    }

    func restoreMatchedModes() async {
        restorePhysicalModes()
        guard let id = activeVirtualDisplayID, settings.originalModes?["virtual"] != nil else { return }
        try? await restoreMode(id, onlyIfUnchanged: true)
    }

    func restoreMode(_ id: CGDirectDisplayID, onlyIfUnchanged: Bool = false) async throws {
        let key = stableID(id)
        guard let current = currentMode(for: id) else {
            throw PlatformError("This display is unavailable.", status: 404)
        }
        guard let original = settings.originalModes?[key] else { return }
        if onlyIfUnchanged, let applied = settings.appliedModes?[key], !applied.matches(current) {
            var next = settings
            next.originalModes?[key] = nil
            next.appliedModes?[key] = nil
            try save(next)
            return
        }
        var restoredVirtual: VirtualSpec?
        if !original.matches(current) {
            if id == activeVirtualDisplayID {
                let spec = VirtualSpec(
                    width: original.width,
                    height: original.height,
                    hiDPI: original.pixelWidth > original.width,
                    refreshRate: original.refreshRate
                )
                let appliedRate = try await applyVirtual(spec)
                restoredVirtual = VirtualSpec(
                    width: spec.width,
                    height: spec.height,
                    hiDPI: spec.hiDPI,
                    refreshRate: appliedRate
                )
            } else {
                guard let target = original.restored(from: PlatformDisplayMode.available(on: id)) else {
                    throw PlatformError("This display no longer offers its original mode.", status: 422)
                }
                try PlatformDisplayMode.set(target, on: id)
            }
        }
        var next = settings
        if let restoredVirtual { next.virtualDisplay = restoredVirtual }
        next.originalModes?[key] = nil
        next.appliedModes?[key] = nil
        try save(next)
    }

    func row(_ id: CGDirectDisplayID, name: String? = nil) -> [String: Any]? {
        guard let mode = currentMode(for: id) else { return nil }
        let key = stableID(id)
        let virtual = id == activeVirtualDisplayID
        let name = name ?? NSScreen.screens.first { $0.platformDisplayID == id }?.localizedName
        let cgMode = CGDisplayCopyDisplayMode(id)
        let swap = cgMode.map { PlatformDisplayMode.swapsAxes(display: id, mode: $0) } ?? false
        var info: [String: Any] = [
            "id": key, "name": name ?? (virtual ? "TailRemote Display" : "Display"),
            "width": swap ? mode.height : mode.width, "height": swap ? mode.width : mode.height,
            "pixelWidth": swap ? mode.pixelHeight : mode.pixelWidth,
            "pixelHeight": swap ? mode.pixelWidth : mode.pixelHeight, "refreshRate": mode.refreshRate,
            "primary": id == CGMainDisplayID(), "isVirtual": virtual,
            "canRestore": settings.originalModes?[key].map { !$0.matches(mode) } ?? false,
        ]
        if !virtual, let cgMode {
            info["modes"] = PlatformDisplayMode.compatibleModes(on: id, current: cgMode)
        }
        return info
    }

    func list() -> [[String: Any]] {
        var screenNames: [CGDirectDisplayID: String] = [:]
        for screen in NSScreen.screens {
            if let displayID = screen.platformDisplayID {
                screenNames[displayID] = screen.localizedName
            }
        }
        return enumeratedDisplayIDs().compactMap { id in
            row(id, name: screenNames[id])
        }
    }
}

private extension NSScreen {
    var platformDisplayID: CGDirectDisplayID? {
        (deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber)?.uint32Value
    }
}

struct PlatformError: LocalizedError {
    var errorDescription: String?
    var status: Int
    init(_ message: String, status: Int = 500) { errorDescription = message; self.status = status }
}
