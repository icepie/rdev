import AppKit
import Carbon

enum BinaryInputFrame: Equatable {
    case mouseMove(modifiers: UInt8, x: UInt16, y: UInt16, seq: UInt32)
    case mouseButton(down: Bool, modifiers: UInt8, button: UInt8, x: UInt16, y: UInt16, seq: UInt32)
    case wheel(modifiers: UInt8, isPixel: Bool, hasCoords: Bool, x: UInt16, y: UInt16, dx: Float, dy: Float)
    case key(down: Bool, modifiers: UInt8, isRepeat: Bool, code: String)
    case text(String)
    case magnify(phase: UInt8, hasPos: Bool, x: UInt16, y: UInt16, amount: Float)

    static func decode(_ data: Data) -> BinaryInputFrame? {
        guard !data.isEmpty else { return nil }
        return data.withUnsafeBytes { raw -> BinaryInputFrame? in
            guard let base = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return nil }
            let count = raw.count
            let tag = base[0]
            switch tag {
            case 0x01:
                guard count == 10 else { return nil }
                let mods = base[1]
                let x = UInt16(base[2]) | (UInt16(base[3]) << 8)
                let y = UInt16(base[4]) | (UInt16(base[5]) << 8)
                let seq = UInt32(base[6])
                    | (UInt32(base[7]) << 8)
                    | (UInt32(base[8]) << 16)
                    | (UInt32(base[9]) << 24)
                return .mouseMove(modifiers: mods, x: x, y: y, seq: seq)
            case 0x02, 0x03:
                guard count == 11 else { return nil }
                let mods = base[1]
                let button = base[2]
                let x = UInt16(base[3]) | (UInt16(base[4]) << 8)
                let y = UInt16(base[5]) | (UInt16(base[6]) << 8)
                let seq = UInt32(base[7])
                    | (UInt32(base[8]) << 8)
                    | (UInt32(base[9]) << 16)
                    | (UInt32(base[10]) << 24)
                return .mouseButton(down: tag == 0x02, modifiers: mods, button: button, x: x, y: y, seq: seq)
            case 0x04:
                guard count == 15 else { return nil }
                let mods = base[1]
                let flags = base[2]
                let x = UInt16(base[3]) | (UInt16(base[4]) << 8)
                let y = UInt16(base[5]) | (UInt16(base[6]) << 8)
                let dxBits = UInt32(base[7])
                    | (UInt32(base[8]) << 8)
                    | (UInt32(base[9]) << 16)
                    | (UInt32(base[10]) << 24)
                let dyBits = UInt32(base[11])
                    | (UInt32(base[12]) << 8)
                    | (UInt32(base[13]) << 16)
                    | (UInt32(base[14]) << 24)
                let dx = Float(bitPattern: dxBits)
                let dy = Float(bitPattern: dyBits)
                guard dx.isFinite, dy.isFinite else { return nil }
                return .wheel(
                    modifiers: mods,
                    isPixel: (flags & 1) != 0,
                    hasCoords: (flags & 2) != 0,
                    x: x,
                    y: y,
                    dx: dx,
                    dy: dy
                )
            case 0x05, 0x06:
                guard count >= 4 else { return nil }
                let mods = base[1]
                let isRepeat = base[2] != 0
                let codeLen = Int(base[3])
                guard codeLen > 0, count == 4 + codeLen else { return nil }
                let codeBuf = UnsafeBufferPointer(start: base.advanced(by: 4), count: codeLen)
                guard let code = String(bytes: codeBuf, encoding: .utf8) else { return nil }
                return .key(down: tag == 0x05, modifiers: mods, isRepeat: isRepeat, code: code)
            case 0x07:
                guard count >= 3 else { return nil }
                let byteLen = Int(UInt16(base[1]) | (UInt16(base[2]) << 8))
                guard byteLen > 0, count >= 3 + byteLen else { return nil }
                let textBuf = UnsafeBufferPointer(start: base.advanced(by: 3), count: byteLen)
                guard let text = String(bytes: textBuf, encoding: .utf8) else { return nil }
                return .text(text)
            case 0x08:
                guard count == 11 else { return nil }
                let phase = base[1]
                guard phase <= 2 else { return nil }
                let hasPos = (base[2] & 1) != 0
                let x = UInt16(base[3]) | (UInt16(base[4]) << 8)
                let y = UInt16(base[5]) | (UInt16(base[6]) << 8)
                let amountBits = UInt32(base[7])
                    | (UInt32(base[8]) << 8)
                    | (UInt32(base[9]) << 16)
                    | (UInt32(base[10]) << 24)
                let amount = Float(bitPattern: amountBits)
                guard amount.isFinite else { return nil }
                return .magnify(phase: phase, hasPos: hasPos, x: x, y: y, amount: amount)
            default:
                return nil
            }
        }
    }
}

@MainActor
final class PlatformInputSession: NSObject {
    private let sessionID = UUID().uuidString
    private var display: CGDirectDisplayID
    private var bounds: CGRect
    private var keysDown: [CGKeyCode] = []
    private var buttonsDown: [Int64] = []
    private var pinchLocation: CGPoint?
    private var forwardedToDaemon = false
    private var lastPointerSeq: UInt32 = 0
    private var hasPointerSeq = false
    private var lastPointerLocation: CGPoint?
    private var lastClickButton: UInt8 = 0xFF
    private var lastClickTime: TimeInterval = 0
    private var lastClickPoint: CGPoint = .zero
    private var lastClickCount: Int64 = 1
    private let postEvent: (CGEvent) -> Void

    init(display: CGDirectDisplayID) {
        self.display = display
        bounds = CGDisplayBounds(display)
        postEvent = { $0.post(tap: .cghidEventTap) }
        super.init()
        NotificationCenter.default.addObserver(self, selector: #selector(updateBounds),
            name: NSApplication.didChangeScreenParametersNotification, object: nil)
    }

    init(bounds: CGRect, postEvent: @escaping (CGEvent) -> Void) {
        self.display = kCGNullDirectDisplay
        self.bounds = bounds
        self.postEvent = postEvent
        super.init()
    }

    @objc private func updateBounds(_ notification: Notification) {
        bounds = CGDisplayBounds(display)
    }

    func setDisplay(_ newDisplay: CGDirectDisplayID) {
        guard newDisplay != display else { return }
        releaseHeld()
        display = newDisplay
        bounds = CGDisplayBounds(newDisplay)
    }

    func releaseHeld() {
        if let pinchLocation { postMagnify(at: pinchLocation, phase: 4, amount: 0) }
        pinchLocation = nil
        for key in keysDown {
            let event = CGEvent(keyboardEventSource: nil, virtualKey: key, keyDown: false)
            if Self.modifierKeys.contains(key) { event?.type = .flagsChanged }
            event?.flags = []
            if let event { postEvent(event) }
        }
        keysDown.removeAll()
        if !buttonsDown.isEmpty, let point = CGEvent(source: nil)?.location ?? lastPointerLocation {
            for buttonNumber in buttonsDown {
                let up: CGEventType = buttonNumber == 0 ? .leftMouseUp : buttonNumber == 1 ? .rightMouseUp : .otherMouseUp
                if let event = Self.makeMouseEvent(type: up, point: point, cgButtonNumber: buttonNumber) {
                    postEvent(event)
                }
            }
        }
        buttonsDown.removeAll()
        if forwardedToDaemon {
            forwardedToDaemon = false
            PrivilegedInputClient.shared.release(sessionID: sessionID)
        }
    }

    /// The session selects the display. Coordinates are normalized within its captured image.
    func handle(_ data: Data) {
        if IsSecureEventInputEnabled(),
           PrivilegedInputClient.shared.forward(sessionID: sessionID, display: display, data: data) {
            forwardedToDaemon = true
            return
        }
        handleDirect(data)
    }

    func handleDirect(_ data: Data) {
        guard let frame = BinaryInputFrame.decode(data) else { return }
        handleBinary(frame)
    }

    private func handleBinary(_ frame: BinaryInputFrame) {
        switch frame {
        case .mouseMove(let mods, let xRaw, let yRaw, let seq):
            if seq != 0 {
                if hasPointerSeq && Int32(bitPattern: seq &- lastPointerSeq) <= 0 { return }
                lastPointerSeq = seq
                hasPointerSeq = true
            }
            let nx = Double(xRaw) / 65535.0
            let ny = Double(yRaw) / 65535.0
            guard let point = point(normalizedX: nx, normalizedY: ny) else { return }
            let previousLocation = lastPointerLocation
            let buttonNumber: Int64
            let type: CGEventType
            if buttonsDown.contains(0) { (buttonNumber, type) = (0, .leftMouseDragged) }
            else if buttonsDown.contains(1) { (buttonNumber, type) = (1, .rightMouseDragged) }
            else if let other = buttonsDown.first(where: { $0 >= 2 }) { (buttonNumber, type) = (other, .otherMouseDragged) }
            else { (buttonNumber, type) = (0, .mouseMoved) }
            let eventPoint: CGPoint
            let deltaX: Int64
            let deltaY: Int64
            if type == .mouseMoved {
                let resolved = Self.resolvePointerMove(
                    point: point,
                    normalizedX: nx,
                    normalizedY: ny,
                    previous: previousLocation,
                    bounds: bounds
                )
                eventPoint = resolved.point
                deltaX = resolved.deltaX
                deltaY = resolved.deltaY
            } else {
                eventPoint = point
                deltaX = 0
                deltaY = 0
            }
            lastPointerLocation = eventPoint
            guard let event = Self.makeMouseEvent(
                type: type,
                point: eventPoint,
                cgButtonNumber: buttonNumber,
                deltaX: deltaX,
                deltaY: deltaY
            ) else { return }
            event.flags = flags(fromBits: Int(mods))
            postEvent(event)

        case .mouseButton(let down, let mods, let buttonCode, let xRaw, let yRaw, let seq):
            if seq != 0 {
                if !hasPointerSeq || Int32(bitPattern: seq &- lastPointerSeq) > 0 {
                    lastPointerSeq = seq
                    hasPointerSeq = true
                }
            }
            let nx = Double(xRaw) / 65535.0
            let ny = Double(yRaw) / 65535.0
            guard let point = point(normalizedX: nx, normalizedY: ny) else { return }
            lastPointerLocation = point
            guard let buttonNumber = Self.cgButtonNumber(for: Int(buttonCode)) else { return }
            let type: CGEventType = buttonNumber == 0 ? (down ? .leftMouseDown : .leftMouseUp)
                                  : buttonNumber == 1 ? (down ? .rightMouseDown : .rightMouseUp)
                                  : (down ? .otherMouseDown : .otherMouseUp)
            if down {
                let now = ProcessInfo.processInfo.systemUptime
                let adjacent = hypot(point.x - lastClickPoint.x, point.y - lastClickPoint.y) < 5.0
                if buttonCode == lastClickButton && (now - lastClickTime) < 0.48 && adjacent {
                    lastClickCount = min(3, lastClickCount + 1)
                } else {
                    lastClickCount = 1
                }
                lastClickButton = buttonCode
                lastClickTime = now
                lastClickPoint = point
                if !buttonsDown.contains(buttonNumber) { buttonsDown.append(buttonNumber) }
            } else {
                buttonsDown.removeAll { $0 == buttonNumber }
            }
            guard let event = Self.makeMouseEvent(type: type, point: point, cgButtonNumber: buttonNumber) else { return }
            event.setIntegerValueField(.mouseEventClickState, value: lastClickCount)
            event.flags = flags(fromBits: Int(mods))
            postEvent(event)

        case .wheel(let mods, let isPixel, let hasCoords, let xRaw, let yRaw, let dx, let dy):
            let location: CGPoint?
            if hasCoords {
                let nx = Double(xRaw) / 65535.0
            let ny = Double(yRaw) / 65535.0
            guard let point = point(normalizedX: nx, normalizedY: ny) else { return }
                lastPointerLocation = point
                location = point
            } else {
                location = lastPointerLocation ?? CGEvent(source: nil)?.location
            }
            let units: CGScrollEventUnit = isPixel ? .pixel : .line
            guard let event = CGEvent(scrollWheelEvent2Source: nil, units: units, wheelCount: 2,
                                      wheel1: wheelDelta(Double(dy)), wheel2: wheelDelta(Double(dx)), wheel3: 0) else { return }
            if let location {
                event.location = location
            }
            event.flags = flags(fromBits: Int(mods))
            postEvent(event)

        case .key(let down, let mods, let isRepeat, let code):
            postKey(code: code, down: down, modifiers: Int(mods), isRepeat: isRepeat)

        case .text(let text):
            postText(text)

        case .magnify(let phase, let hasPos, let xRaw, let yRaw, let amount):
            let location: CGPoint
            if hasPos {
                let nx = Double(xRaw) / 65535.0
                let ny = Double(yRaw) / 65535.0
                guard let pt = point(normalizedX: nx, normalizedY: ny) else { return }
                location = pt
            } else {
                guard let pt = pinchLocation ?? lastPointerLocation ?? CGEvent(source: nil)?.location else { return }
                location = pt
            }
            switch phase {
            case 0:
                pinchLocation = location
                postMagnify(at: location, phase: 1, amount: 0)
            case 1 where pinchLocation != nil:
                pinchLocation = location
                postMagnify(at: location, phase: 2, amount: Double(amount))
            case 2 where pinchLocation != nil:
                postMagnify(at: location, phase: 4, amount: 0)
                pinchLocation = nil
            default:
                return
            }
        }
    }

    private static func cgButtonNumber(for domButton: Int) -> Int64? {
        switch domButton {
        case 0: return 0
        case 1: return 2
        case 2: return 1
        case 3: return 3
        case 4: return 4
        default: return nil
        }
    }

    static func resolvePointerMove(
        point: CGPoint,
        normalizedX: Double,
        normalizedY: Double,
        previous: CGPoint?,
        bounds: CGRect
    ) -> (point: CGPoint, deltaX: Int64, deltaY: Int64) {
        var resolved = point
        let atLeft = !bounds.isEmpty && normalizedX <= 0
        let atRight = !bounds.isEmpty && !atLeft && normalizedX >= 1
        let atBottom = !bounds.isEmpty && normalizedY >= 1
        if atLeft {
            resolved.x = bounds.minX
        } else if atRight {
            resolved.x = bounds.maxX - 1
        }
        if atBottom {
            resolved.y = bounds.maxY - 1
        }
        var dx: Int64 = previous.map { Int64((resolved.x - $0.x).rounded()) } ?? 0
        var dy: Int64 = previous.map { Int64((resolved.y - $0.y).rounded()) } ?? 0
        if atLeft {
            dx = min(dx, -4)
        } else if atRight {
            dx = max(dx, 4)
        }
        if atBottom {
            dy = max(dy, 4)
        }
        return (resolved, dx, dy)
    }

    private static func makeMouseEvent(
        type: CGEventType,
        point: CGPoint,
        cgButtonNumber: Int64,
        deltaX: Int64 = 0,
        deltaY: Int64 = 0
    ) -> CGEvent? {
        let button: CGMouseButton = cgButtonNumber == 0 ? .left : cgButtonNumber == 1 ? .right : .center
        guard let event = CGEvent(mouseEventSource: nil, mouseType: type, mouseCursorPosition: point, mouseButton: button) else { return nil }
        if cgButtonNumber >= 2 {
            event.setIntegerValueField(.mouseEventButtonNumber, value: cgButtonNumber)
        }
        if deltaX != 0 {
            event.setIntegerValueField(.mouseEventDeltaX, value: deltaX)
        }
        if deltaY != 0 {
            event.setIntegerValueField(.mouseEventDeltaY, value: deltaY)
        }
        return event
    }

    private func postKey(code: String, down: Bool, modifiers: Int, isRepeat: Bool) {
        guard let key = Self.keyCodes[code],
              let event = CGEvent(keyboardEventSource: nil, virtualKey: key, keyDown: down) else { return }
        if down {
            if !keysDown.contains(key) { keysDown.append(key) }
        } else {
            keysDown.removeAll { $0 == key }
        }
        if Self.modifierKeys.contains(key) { event.type = .flagsChanged }
        var eventFlags = flags(fromBits: modifiers)
        if let classification = Self.keyClassificationFlags[key] {
            eventFlags.formUnion(classification)
        }
        if keysDown.contains(Self.fnKeyCode) {
            eventFlags.insert(.maskSecondaryFn)
        }
        event.flags = eventFlags
        if isRepeat { event.setIntegerValueField(.keyboardEventAutorepeat, value: 1) }
        postEvent(event)
    }

    struct TextKeyStroke: Equatable {
        let keyCode: CGKeyCode
        let flags: CGEventFlags
    }

    private func postText(_ text: String) {
        let layoutMap = Self.currentKeyboardLayoutASCIIMap()
        for character in text {
            if let stroke = Self.resolveASCIITextKeyStroke(for: character, layoutMap: layoutMap) {
                for down in [true, false] {
                    guard let event = CGEvent(keyboardEventSource: nil, virtualKey: stroke.keyCode, keyDown: down) else { return }
                    event.flags = stroke.flags
                    postEvent(event)
                }
            } else {
                let units = Array(String(character).utf16)
                for down in [true, false] {
                    guard let event = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: down) else { return }
                    event.flags = []
                    event.keyboardSetUnicodeString(stringLength: units.count, unicodeString: units)
                    postEvent(event)
                }
            }
        }
    }

    static func resolveASCIITextKeyStroke(
        for character: Character,
        layoutMap: [UInt16: TextKeyStroke]? = nil
    ) -> TextKeyStroke? {
        if character == "\n" || character == "\r" || character == "\r\n" {
            return TextKeyStroke(keyCode: 0x24, flags: [])
        }
        if character == "\t" {
            return TextKeyStroke(keyCode: 0x30, flags: [])
        }
        let scalars = character.unicodeScalars
        guard scalars.count == 1, let scalar = scalars.first,
              scalar.value >= 0x20, scalar.value <= 0x7E else {
            return nil
        }
        let utf16 = UInt16(scalar.value)
        if let layoutMap, let mapped = layoutMap[utf16] {
            return mapped
        }
        return usANSIKeyStrokes[utf16]
    }

    private static var cachedLayoutSourceKey: String?
    private static var cachedLayoutASCIIMap: [UInt16: TextKeyStroke] = [:]

    private static func inputSourceID(_ source: TISInputSource) -> String {
        guard let raw = TISGetInputSourceProperty(source, kTISPropertyInputSourceID) else { return "" }
        return Unmanaged<CFString>.fromOpaque(raw).takeUnretainedValue() as String
    }

    private static func mergeLayoutASCIIMap(from source: TISInputSource, into map: inout [UInt16: TextKeyStroke]) {
        guard let raw = TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData) else { return }
        let data = Unmanaged<CFData>.fromOpaque(raw).takeUnretainedValue()
        guard let bytes = CFDataGetBytePtr(data) else { return }
        let layoutPtr = bytes.withMemoryRebound(to: UCKeyboardLayout.self, capacity: 1) { $0 }
        let kbdType = UInt32(LMGetKbdType())
        let modifierLevels: [(UInt32, CGEventFlags)] = [
            (0, []),
            (UInt32(shiftKey >> 8) & 0xFF, .maskShift),
            (UInt32(optionKey >> 8) & 0xFF, .maskAlternate),
            (UInt32((shiftKey | optionKey) >> 8) & 0xFF, [.maskShift, .maskAlternate]),
        ]
        for (modState, flags) in modifierLevels {
            for keyCode in textLookupKeyCodes {
                var deadKeyState: UInt32 = 0
                var chars = [UniChar](repeating: 0, count: 4)
                var actualLen = 0
                let status = UCKeyTranslate(
                    layoutPtr,
                    keyCode,
                    UInt16(kUCKeyActionDown),
                    modState,
                    kbdType,
                    OptionBits(kUCKeyTranslateNoDeadKeysBit),
                    &deadKeyState,
                    chars.count,
                    &actualLen,
                    &chars
                )
                if status == noErr, deadKeyState == 0, actualLen == 1,
                   chars[0] >= 0x20, chars[0] <= 0x7E, map[chars[0]] == nil {
                    map[chars[0]] = TextKeyStroke(keyCode: keyCode, flags: flags)
                }
            }
        }
    }

    static func currentKeyboardLayoutASCIIMap() -> [UInt16: TextKeyStroke] {
        let current = TISCopyCurrentKeyboardLayoutInputSource()?.takeRetainedValue()
        let ascii = TISCopyCurrentASCIICapableKeyboardLayoutInputSource()?.takeRetainedValue()
        let cacheKey = "\(current.map(inputSourceID) ?? "")|\(ascii.map(inputSourceID) ?? "")"
        if cachedLayoutSourceKey == cacheKey {
            return cachedLayoutASCIIMap
        }
        var map: [UInt16: TextKeyStroke] = [:]
        map.reserveCapacity(95)
        if let current {
            mergeLayoutASCIIMap(from: current, into: &map)
        }
        if let ascii, map.count < 95 {
            mergeLayoutASCIIMap(from: ascii, into: &map)
        }
        cachedLayoutSourceKey = cacheKey
        cachedLayoutASCIIMap = map
        return map
    }

    private static let textLookupKeyCodes: [CGKeyCode] = [
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
        0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23,
        0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x31,
        0x32, 0x5D, 0x5E,
    ]

    static let usANSIKeyStrokes: [UInt16: TextKeyStroke] = {
        let pairs: [(String, CGKeyCode, Bool)] = [
            ("a", 0x00, false), ("A", 0x00, true), ("s", 0x01, false), ("S", 0x01, true),
            ("d", 0x02, false), ("D", 0x02, true), ("f", 0x03, false), ("F", 0x03, true),
            ("h", 0x04, false), ("H", 0x04, true), ("g", 0x05, false), ("G", 0x05, true),
            ("z", 0x06, false), ("Z", 0x06, true), ("x", 0x07, false), ("X", 0x07, true),
            ("c", 0x08, false), ("C", 0x08, true), ("v", 0x09, false), ("V", 0x09, true),
            ("b", 0x0B, false), ("B", 0x0B, true), ("q", 0x0C, false), ("Q", 0x0C, true),
            ("w", 0x0D, false), ("W", 0x0D, true), ("e", 0x0E, false), ("E", 0x0E, true),
            ("r", 0x0F, false), ("R", 0x0F, true), ("y", 0x10, false), ("Y", 0x10, true),
            ("t", 0x11, false), ("T", 0x11, true), ("1", 0x12, false), ("!", 0x12, true),
            ("2", 0x13, false), ("@", 0x13, true), ("3", 0x14, false), ("#", 0x14, true),
            ("4", 0x15, false), ("$", 0x15, true), ("6", 0x16, false), ("^", 0x16, true),
            ("5", 0x17, false), ("%", 0x17, true), ("=", 0x18, false), ("+", 0x18, true),
            ("9", 0x19, false), ("(", 0x19, true), ("7", 0x1A, false), ("&", 0x1A, true),
            ("-", 0x1B, false), ("_", 0x1B, true), ("8", 0x1C, false), ("*", 0x1C, true),
            ("0", 0x1D, false), (")", 0x1D, true), ("]", 0x1E, false), ("}", 0x1E, true),
            ("o", 0x1F, false), ("O", 0x1F, true), ("u", 0x20, false), ("U", 0x20, true),
            ("[", 0x21, false), ("{", 0x21, true), ("i", 0x22, false), ("I", 0x22, true),
            ("p", 0x23, false), ("P", 0x23, true), ("l", 0x25, false), ("L", 0x25, true),
            ("j", 0x26, false), ("J", 0x26, true), ("'", 0x27, false), ("\"", 0x27, true),
            ("k", 0x28, false), ("K", 0x28, true), (";", 0x29, false), (":", 0x29, true),
            ("\\", 0x2A, false), ("|", 0x2A, true), (",", 0x2B, false), ("<", 0x2B, true),
            ("/", 0x2C, false), ("?", 0x2C, true), ("n", 0x2D, false), ("N", 0x2D, true),
            ("m", 0x2E, false), ("M", 0x2E, true), (".", 0x2F, false), (">", 0x2F, true),
            (" ", 0x31, false), ("`", 0x32, false), ("~", 0x32, true),
        ]
        var map: [UInt16: TextKeyStroke] = [:]
        map.reserveCapacity(pairs.count)
        for (str, code, shifted) in pairs {
            map[str.utf16.first!] = TextKeyStroke(keyCode: code, flags: shifted ? .maskShift : [])
        }
        return map
    }()

    private func postMagnify(at point: CGPoint, phase: Int64, amount: Double) {
        guard let event = CGEvent(source: nil) else { return }
        event.type = CGEventType(rawValue: 29)!
        event.location = point
        event.setIntegerValueField(CGEventField(rawValue: 110)!, value: 8)
        event.setIntegerValueField(CGEventField(rawValue: 132)!, value: phase)
        event.setDoubleValueField(CGEventField(rawValue: 113)!, value: amount)
        postEvent(event)
    }

    private func point(normalizedX x: Double, normalizedY y: Double) -> CGPoint? {
        guard !bounds.isEmpty else { return nil }
        return CGPoint(x: bounds.minX + min(max(x, 0), 1) * (bounds.width - 1),
                       y: bounds.minY + min(max(y, 0), 1) * (bounds.height - 1))
    }

    private func wheelDelta(_ webDelta: Double) -> Int32 {
        Int32(min(max(-webDelta.rounded(), Double(Int32.min)), Double(Int32.max)))
    }

    private func flags(fromBits bits: Int) -> CGEventFlags {
        var flags: CGEventFlags = []
        if bits & 1 != 0 { flags.insert(.maskShift) }
        if bits & 2 != 0 { flags.insert(.maskControl) }
        if bits & 4 != 0 { flags.insert(.maskAlternate) }
        if bits & 8 != 0 { flags.insert(.maskCommand) }
        if bits & 16 != 0 { flags.insert(.maskAlphaShift) }
        return flags
    }

    private static let fnKeyCode: CGKeyCode = 0x3F
    private static let modifierKeys: ClosedRange<CGKeyCode> = 0x36...0x3F
    private static let nativeKeyClassificationFlags: CGEventFlags = [
        .maskNumericPad,
        .maskHelp,
        .maskSecondaryFn,
    ]
    private static let keyClassificationFlags: [CGKeyCode: CGEventFlags] = {
        let source = CGEventSource(stateID: .privateState)
        var map: [CGKeyCode: CGEventFlags] = [:]
        for key in keyCodes.values where !modifierKeys.contains(key) && map[key] == nil {
            if let flags = CGEvent(keyboardEventSource: source, virtualKey: key, keyDown: true)?
                .flags.intersection(nativeKeyClassificationFlags),
               !flags.isEmpty {
                map[key] = flags
            }
        }
        return map
    }()

    private static let keyCodes: [String: CGKeyCode] = {
        let table = """
        KeyA,KeyS,KeyD,KeyF,KeyH,KeyG,KeyZ,KeyX,KeyC,KeyV,IntlBackslash,KeyB,KeyQ,KeyW,KeyE,KeyR,KeyY,KeyT,\
        Digit1,Digit2,Digit3,Digit4,Digit6,Digit5,Equal,Digit9,Digit7,Minus,Digit8,Digit0,BracketRight,KeyO,\
        KeyU,BracketLeft,KeyI,KeyP,Enter,KeyL,KeyJ,Quote,KeyK,Semicolon,Backslash|IntlHash,Comma,Slash,KeyN,KeyM,Period,\
        Tab,Space,Backquote,Backspace,,Escape,MetaRight,MetaLeft,ShiftLeft,CapsLock,AltLeft,ControlLeft,\
        ShiftRight,AltRight,ControlRight,Fn,F17,NumpadDecimal,,NumpadMultiply,,NumpadAdd,,NumLock,\
        AudioVolumeUp,AudioVolumeDown,AudioVolumeMute,NumpadDivide,NumpadEnter,,NumpadSubtract,F18,F19,\
        NumpadEqual,Numpad0,Numpad1,Numpad2,Numpad3,Numpad4,Numpad5,Numpad6,Numpad7,F20,Numpad8,Numpad9,\
        IntlYen,IntlRo,NumpadComma,F5,F6,F7,F3,F8,F9,Lang2,F11,Lang1,F13,F16,F14,,F10,ContextMenu,F12,,F15,\
        Insert|Help,Home,PageUp,Delete,F4,End,F2,PageDown,F1,ArrowLeft,ArrowRight,ArrowDown,ArrowUp
        """
        var map: [String: CGKeyCode] = [:]
        map.reserveCapacity(120)
        for (i, slot) in table.split(separator: ",", omittingEmptySubsequences: false).enumerated() where !slot.isEmpty {
            let code = CGKeyCode(i)
            for name in slot.split(separator: "|") {
                map[String(name)] = code
            }
        }
        return map
    }()
}
