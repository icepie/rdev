import CoreGraphics

struct PlatformDisplayMode {
    let id: Int32
    let width: Int
    let height: Int
    let pixelWidth: Int
    let pixelHeight: Int
    let refreshRate: Double

    init(_ mode: CGDisplayMode) {
        id = mode.ioDisplayModeID
        width = mode.width
        height = mode.height
        pixelWidth = mode.pixelWidth
        pixelHeight = mode.pixelHeight
        refreshRate = mode.refreshRate
    }

    init(id: Int32 = 0, width: Int, height: Int, pixelWidth: Int, pixelHeight: Int, refreshRate: Double) {
        self.id = id
        self.width = width
        self.height = height
        self.pixelWidth = pixelWidth
        self.pixelHeight = pixelHeight
        self.refreshRate = refreshRate
    }

    init?(dictionary dict: [String: Any]) {
        guard let idVal = JSONObject.int(dict, "id"), let id32 = Int32(exactly: idVal),
              let width = JSONObject.int(dict, "width"),
              let height = JSONObject.int(dict, "height"),
              let pixelWidth = JSONObject.int(dict, "pixelWidth"),
              let pixelHeight = JSONObject.int(dict, "pixelHeight"),
              let refreshRate = JSONObject.double(dict, "refreshRate") else { return nil }
        self.id = id32
        self.width = width
        self.height = height
        self.pixelWidth = pixelWidth
        self.pixelHeight = pixelHeight
        self.refreshRate = refreshRate
    }

    var dictionary: [String: Any] {
        [
            "id": Int(id),
            "width": width,
            "height": height,
            "pixelWidth": pixelWidth,
            "pixelHeight": pixelHeight,
            "refreshRate": refreshRate,
        ]
    }

    func matches(_ mode: PlatformDisplayMode) -> Bool {
        width == mode.width && height == mode.height &&
        pixelWidth == mode.pixelWidth && pixelHeight == mode.pixelHeight &&
        abs(mode.refreshRate - refreshRate) < 0.01
    }

    func matches(_ mode: CGDisplayMode) -> Bool {
        matches(PlatformDisplayMode(mode))
    }

    func restored(from modes: [CGDisplayMode]) -> CGDisplayMode? {
        let candidates = modes.filter(matches)
        return candidates.first { $0.ioDisplayModeID == id } ?? candidates.first
    }

    static func available(on display: CGDirectDisplayID) -> [CGDisplayMode] {
        let options = [kCGDisplayShowDuplicateLowResolutionModes: true] as CFDictionary
        return CGDisplayCopyAllDisplayModes(display, options) as? [CGDisplayMode] ?? []
    }

    static func swapsAxes(display: CGDirectDisplayID, mode: CGDisplayMode) -> Bool {
        let size = CGDisplayBounds(display).size
        return mode.width != mode.height && Int(size.width) == mode.height && Int(size.height) == mode.width
    }

    static func isRefreshRateCompatible(_ rate: Double, with currentRate: Double) -> Bool {
        if abs(rate - currentRate) < 0.1 { return true }
        let preferredRate = currentRate > 0 ? currentRate : 60
        let minimumRate = min(preferredRate, 60) - 0.1
        return rate >= minimumRate
    }

    static func compatibleModes(on display: CGDirectDisplayID, current: CGDisplayMode) -> [[Int]] {
        let swap = swapsAxes(display: display, mode: current)
        return compatibleModes(
            current: PlatformDisplayMode(current),
            candidates: available(on: display).map { (PlatformDisplayMode($0), $0.isUsableForDesktopGUI()) },
            swap: swap
        )
    }

    static func compatibleModes(
        current: PlatformDisplayMode,
        candidates: [(mode: PlatformDisplayMode, usable: Bool)],
        swap: Bool
    ) -> [[Int]] {
        var seen = Set<UInt64>()
        var result: [[Int]] = []
        func appendIfValid(_ mode: PlatformDisplayMode) {
            let scale: Int
            if mode.pixelWidth == mode.width * 2 && mode.pixelHeight == mode.height * 2 {
                scale = 2
            } else if mode.pixelWidth == mode.width && mode.pixelHeight == mode.height {
                scale = 1
            } else {
                return
            }
            let width = swap ? mode.height : mode.width
            let height = swap ? mode.width : mode.height
            let key = (UInt64(width) << 34) | (UInt64(height) << 2) | UInt64(scale)
            if seen.insert(key).inserted {
                result.append([width, height, scale])
            }
        }
        appendIfValid(current)
        for (mode, usable) in candidates where usable && isRefreshRateCompatible(mode.refreshRate, with: current.refreshRate) {
            appendIfValid(mode)
        }
        return result
    }

    static func matching(on display: CGDirectDisplayID, current: CGDisplayMode,
                         width: Int, height: Int, hiDPI: Bool) -> CGDisplayMode? {
        let swap = swapsAxes(display: display, mode: current)
        let logicalWidth = swap ? height : width
        let logicalHeight = swap ? width : height
        let scale = hiDPI ? 2 : 1
        func fits(_ mode: CGDisplayMode) -> Bool {
            mode.width == logicalWidth && mode.height == logicalHeight &&
            mode.pixelWidth == mode.width * scale && mode.pixelHeight == mode.height * scale
        }
        if fits(current) { return current }
        let candidates = available(on: display).filter { fits($0) && $0.isUsableForDesktopGUI() }
        let rate = current.refreshRate
        if let sameRate = candidates.first(where: { abs($0.refreshRate - rate) < 0.1 }) { return sameRate }
        let preferredRate = rate > 0 ? rate : 60
        return candidates.filter { isRefreshRateCompatible($0.refreshRate, with: rate) }.min {
            abs($0.refreshRate - preferredRate) < abs($1.refreshRate - preferredRate)
        }
    }

    static func set(_ mode: CGDisplayMode, on display: CGDirectDisplayID) throws {
        var config: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&config) == .success else { throw PlatformError("Cannot configure displays.") }
        let result = CGConfigureDisplayWithDisplayMode(config, display, mode, nil)
        guard result == .success else {
            CGCancelDisplayConfiguration(config)
            throw PlatformError("macOS could not set this display mode (\(result.rawValue)).")
        }
        let commit = CGCompleteDisplayConfiguration(config, .forSession)
        guard commit == .success else { throw PlatformError("macOS could not apply this display mode (\(commit.rawValue)).") }
    }
}
