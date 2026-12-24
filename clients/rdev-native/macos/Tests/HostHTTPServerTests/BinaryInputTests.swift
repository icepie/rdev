import AppKit
import Foundation
import XCTest
@testable import TailRemote

final class BinaryInputTests: XCTestCase {
    func testDecodeMouseMove() {
        // type=0x01, mods=0x05 (Shift|Alt), x=0x8000 (32768), y=0xFFFF (65535), seq=0x01020304
        let bytes: [UInt8] = [
            0x01,
            0x05,
            0x00, 0x80,
            0xFF, 0xFF,
            0x04, 0x03, 0x02, 0x01,
        ]
        let frame = BinaryInputFrame.decode(Data(bytes))
        XCTAssertEqual(frame, .mouseMove(modifiers: 0x05, x: 32768, y: 65535, seq: 0x01020304))
    }

    func testDecodeMouseDownAndUp() {
        // mousedown: type=0x02, mods=0x08 (Meta), button=2 (right), x=0x0000, y=0x4000, seq=42
        let downBytes: [UInt8] = [
            0x02,
            0x08,
            0x02,
            0x00, 0x00,
            0x00, 0x40,
            0x2A, 0x00, 0x00, 0x00,
        ]
        XCTAssertEqual(
            BinaryInputFrame.decode(Data(downBytes)),
            .mouseButton(down: true, modifiers: 0x08, button: 2, x: 0, y: 16384, seq: 42)
        )

        // mouseup: type=0x03, mods=0x00, button=0 (left), x=0x1234, y=0x5678, seq=43
        let upBytes: [UInt8] = [
            0x03,
            0x00,
            0x00,
            0x34, 0x12,
            0x78, 0x56,
            0x2B, 0x00, 0x00, 0x00,
        ]
        XCTAssertEqual(
            BinaryInputFrame.decode(Data(upBytes)),
            .mouseButton(down: false, modifiers: 0x00, button: 0, x: 0x1234, y: 0x5678, seq: 43)
        )
    }

    private static func makeMoveFrame(mods: UInt8 = 0, x: UInt16, y: UInt16, seq: UInt32) -> Data {
        var data = Data([0x01, mods])
        var xLE = x.littleEndian
        var yLE = y.littleEndian
        var seqLE = seq.littleEndian
        withUnsafeBytes(of: &xLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &yLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &seqLE) { data.append(contentsOf: $0) }
        return data
    }

    private static func makeButtonFrame(down: Bool, mods: UInt8 = 0, button: UInt8 = 0, x: UInt16, y: UInt16, seq: UInt32) -> Data {
        var data = Data([down ? 0x02 : 0x03, mods, button])
        var xLE = x.littleEndian
        var yLE = y.littleEndian
        var seqLE = seq.littleEndian
        withUnsafeBytes(of: &xLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &yLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &seqLE) { data.append(contentsOf: $0) }
        return data
    }

    private static func makeWheelFrame(mods: UInt8 = 0, isPixel: Bool = true, hasCoords: Bool = true, x: UInt16 = 0, y: UInt16 = 0, dx: Float, dy: Float) -> Data {
        let flags: UInt8 = (isPixel ? 1 : 0) | (hasCoords ? 2 : 0)
        var data = Data([0x04, mods, flags])
        var xLE = x.littleEndian
        var yLE = y.littleEndian
        var dxLE = dx.bitPattern.littleEndian
        var dyLE = dy.bitPattern.littleEndian
        withUnsafeBytes(of: &xLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &yLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &dxLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &dyLE) { data.append(contentsOf: $0) }
        return data
    }

    func testDecodeWheelFractionalAndFlags() {
        let pixelFrame = Self.makeWheelFrame(
            mods: 0x02,
            isPixel: true,
            hasCoords: true,
            x: 0x8000,
            y: 0x4000,
            dx: -12.5,
            dy: 3.25
        )

        XCTAssertEqual(pixelFrame.count, 15)
        XCTAssertEqual(
            BinaryInputFrame.decode(pixelFrame),
            .wheel(modifiers: 0x02, isPixel: true, hasCoords: true, x: 0x8000, y: 0x4000, dx: -12.5, dy: 3.25)
        )

        // flags=0 -> line units, no coords
        var lineFrame = pixelFrame
        lineFrame[2] = 0x00
        XCTAssertEqual(
            BinaryInputFrame.decode(lineFrame),
            .wheel(modifiers: 0x02, isPixel: false, hasCoords: false, x: 0x8000, y: 0x4000, dx: -12.5, dy: 3.25)
        )
    }

    func testDecodeWheelRejectsNonFiniteFloats() {
        let nanFrame = Self.makeWheelFrame(dx: .nan, dy: 0)
        XCTAssertNil(BinaryInputFrame.decode(nanFrame))

        let infFrame = Self.makeWheelFrame(dx: 0, dy: .infinity)
        XCTAssertNil(BinaryInputFrame.decode(infFrame))
    }

    func testDecodeKeyDownAndUp() {
        let downCode = Array("KeyA".utf8)
        let downBytes: [UInt8] = [0x05, 0x09, 0x01, UInt8(downCode.count)] + downCode
        XCTAssertEqual(
            BinaryInputFrame.decode(Data(downBytes)),
            .key(down: true, modifiers: 0x09, isRepeat: true, code: "KeyA")
        )

        let upCode = Array("ShiftLeft".utf8)
        let upBytes: [UInt8] = [0x06, 0x00, 0x00, UInt8(upCode.count)] + upCode
        XCTAssertEqual(
            BinaryInputFrame.decode(Data(upBytes)),
            .key(down: false, modifiers: 0x00, isRepeat: false, code: "ShiftLeft")
        )
    }

    func testDecodeRejectsInvalidAndJSONPayloads() {
        // Empty
        XCTAssertNil(BinaryInputFrame.decode(Data()))
        // JSON payload starts with '{' (0x7B)
        XCTAssertNil(BinaryInputFrame.decode(Data("{\"type\":\"pointer\"}".utf8)))
        // Plain control strings
        XCTAssertNil(BinaryInputFrame.decode(Data("request-keyframe".utf8)))
        XCTAssertNil(BinaryInputFrame.decode(Data("video-ready".utf8)))
        // Unknown tags
        XCTAssertNil(BinaryInputFrame.decode(Data([0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x09, 0, 0, 0, 0, 0, 0, 0, 0, 0])))
        // Truncated / oversized fixed frames
        XCTAssertNil(BinaryInputFrame.decode(Data([0x01, 0, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x04, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x04, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x04, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])))
        // Invalid key codeLen (0, truncated, trailing garbage, invalid UTF-8)
        XCTAssertNil(BinaryInputFrame.decode(Data([0x05, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x05, 0, 0, 4, 0x4B, 0x65])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x05, 0, 0, 2, 0x4B, 0x65, 0x79])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x05, 0, 0, 2, 0xFF, 0xFE])))
        // Invalid BIN_TEXT (0x07): truncated header, zero length, truncated body, invalid UTF-8
        XCTAssertNil(BinaryInputFrame.decode(Data([0x07])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x07, 0x01])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x07, 0x00, 0x00])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x07, 0x04, 0x00, 0x61, 0x62])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x07, 0x02, 0x00, 0xFF, 0xFE])))
        // Invalid BIN_MAGNIFY (0x08): wrong length, invalid phase, non-finite amount
        XCTAssertNil(BinaryInputFrame.decode(Data([0x08, 0, 1, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Data([0x08, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0])))
        XCTAssertNil(BinaryInputFrame.decode(Self.makeMagnifyFrame(phase: 3, hasPos: true, x: 0, y: 0, amount: 0.1)))
        XCTAssertNil(BinaryInputFrame.decode(Self.makeMagnifyFrame(phase: 1, hasPos: true, x: 0, y: 0, amount: .nan)))
        XCTAssertNil(BinaryInputFrame.decode(Self.makeMagnifyFrame(phase: 1, hasPos: true, x: 0, y: 0, amount: .infinity)))
    }

    private static func makeTextFrame(_ text: String) -> Data {
        let utf8 = Array(text.utf8)
        var data = Data([0x07])
        var lenLE = UInt16(utf8.count).littleEndian
        withUnsafeBytes(of: &lenLE) { data.append(contentsOf: $0) }
        data.append(contentsOf: utf8)
        return data
    }

    private static func makeMagnifyFrame(phase: UInt8, hasPos: Bool, x: UInt16, y: UInt16, amount: Float) -> Data {
        var data = Data([0x08, phase, hasPos ? 1 : 0])
        var xLE = x.littleEndian
        var yLE = y.littleEndian
        var amountLE = amount.bitPattern.littleEndian
        withUnsafeBytes(of: &xLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &yLE) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: &amountLE) { data.append(contentsOf: $0) }
        return data
    }

    func testDecodeTextAndMagnifyFrames() {
        let textFrame = Self.makeTextFrame("Hi 世界 😀")
        XCTAssertEqual(BinaryInputFrame.decode(textFrame), .text("Hi 世界 😀"))

        let padded = textFrame + Data([0x00, 0x00])
        XCTAssertEqual(BinaryInputFrame.decode(padded), .text("Hi 世界 😀"))

        let magBegin = Self.makeMagnifyFrame(phase: 0, hasPos: true, x: 0x8000, y: 0x4000, amount: 0.0)
        XCTAssertEqual(magBegin.count, 11)
        XCTAssertEqual(
            BinaryInputFrame.decode(magBegin),
            .magnify(phase: 0, hasPos: true, x: 0x8000, y: 0x4000, amount: 0.0)
        )

        let magChange = Self.makeMagnifyFrame(phase: 1, hasPos: false, x: 0, y: 0, amount: -0.25)
        XCTAssertEqual(
            BinaryInputFrame.decode(magChange),
            .magnify(phase: 1, hasPos: false, x: 0, y: 0, amount: -0.25)
        )

        XCTAssertNil(BinaryInputFrame.decode(Data(#"{"type":"pointer","action":"move","x":0.5,"y":0.5}"#.utf8)))
        XCTAssertNil(BinaryInputFrame.decode(Data(#"{"type":"text","text":"abc"}"#.utf8)))
    }

    @MainActor
    func testStaleMoveRejectedWhileButtonHeld() {
        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: CGRect(x: 0, y: 0, width: 1001, height: 1001)) {
            posted.append($0)
        }

        // mousedown seq=11 arrives on ordered channel
        session.handleDirect(Self.makeButtonFrame(down: true, button: 0, x: 0x8000, y: 0x8000, seq: 11))
        XCTAssertEqual(posted.count, 1)
        XCTAssertEqual(posted[0].type, .leftMouseDown)

        // Stale unordered hover mousemove seq=10 arrives while left button is held: must be rejected!
        session.handleDirect(Self.makeMoveFrame(x: 0x1000, y: 0x1000, seq: 10))
        XCTAssertEqual(posted.count, 1)

        // Duplicate seq=11 while button held: also rejected
        session.handleDirect(Self.makeMoveFrame(x: 0x2000, y: 0x2000, seq: 11))
        XCTAssertEqual(posted.count, 1)

        // Fresh drag mousemove seq=12 arrives: accepted as leftMouseDragged
        session.handleDirect(Self.makeMoveFrame(x: 0xC000, y: 0xC000, seq: 12))
        XCTAssertEqual(posted.count, 2)
        XCTAssertEqual(posted[1].type, .leftMouseDragged)
        XCTAssertEqual(posted[1].location.x, Double(0xC000) / 65535.0 * 1000.0, accuracy: 0.5)
        XCTAssertEqual(posted[1].location.y, Double(0xC000) / 65535.0 * 1000.0, accuracy: 0.5)
    }

    @MainActor
    func testPointerSeqWraparound() {
        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: CGRect(x: 0, y: 0, width: 1001, height: 1001)) {
            posted.append($0)
        }

        // First seq at 0xFFFF_FFFF is always accepted
        session.handleDirect(Self.makeMoveFrame(x: 0x1000, y: 0x1000, seq: 0xFFFF_FFFF))
        XCTAssertEqual(posted.count, 1)

        // Wraparound 0xFFFF_FFFF -> 1 must be accepted
        session.handleDirect(Self.makeMoveFrame(x: 0x2000, y: 0x2000, seq: 1))
        XCTAssertEqual(posted.count, 2)

        // Delayed pre-wraparound frame 0xFFFF_FFFF must be rejected
        session.handleDirect(Self.makeMoveFrame(x: 0x3000, y: 0x3000, seq: 0xFFFF_FFFF))
        XCTAssertEqual(posted.count, 2)

        // Older button seq=0xFFFF_FFFE executes but must NOT regress lastPointerSeq below 1
        session.handleDirect(Self.makeButtonFrame(down: true, button: 0, x: 0x2000, y: 0x2000, seq: 0xFFFF_FFFE))
        XCTAssertEqual(posted.count, 3)
        XCTAssertEqual(posted[2].type, .leftMouseDown)

        // Reject repeated seq=1 at lastPointerSeq=1
        session.handleDirect(Self.makeMoveFrame(x: 0x4000, y: 0x4000, seq: 1))
        XCTAssertEqual(posted.count, 3)

        // seq=2 is newer, accepted as drag
        session.handleDirect(Self.makeMoveFrame(x: 0x5000, y: 0x5000, seq: 2))
        XCTAssertEqual(posted.count, 4)
        XCTAssertEqual(posted[3].type, .leftMouseDragged)

        // Also verify button-initiated wraparound (button seq=0xFFFF_FFFF -> move seq=1)
        var posted2: [CGEvent] = []
        let session2 = PlatformInputSession(bounds: CGRect(x: 0, y: 0, width: 1001, height: 1001)) {
            posted2.append($0)
        }
        session2.handleDirect(Self.makeButtonFrame(down: true, button: 0, x: 0x1000, y: 0x1000, seq: 0xFFFF_FFFF))
        session2.handleDirect(Self.makeMoveFrame(x: 0x2000, y: 0x2000, seq: 1))
        XCTAssertEqual(posted2.count, 2)
        XCTAssertEqual(posted2[1].type, .leftMouseDragged)
    }

    @MainActor
    func testBinaryWheelAppliesCoordinates() {
        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: CGRect(x: 100, y: 200, width: 1001, height: 501)) {
            posted.append($0)
        }

        // Wheel with hasCoords=true must apply (x, y) to scroll event location
        session.handleDirect(Self.makeWheelFrame(
            mods: 0x01,
            isPixel: true,
            hasCoords: true,
            x: 0x8000,
            y: 0x4000,
            dx: -12.5,
            dy: 3.25
        ))
        XCTAssertEqual(posted.count, 1)
        XCTAssertEqual(posted[0].type, .scrollWheel)
        let expectedX = 100.0 + Double(0x8000) / 65535.0 * 1000.0
        let expectedY = 200.0 + Double(0x4000) / 65535.0 * 500.0
        XCTAssertEqual(posted[0].location.x, expectedX, accuracy: 0.5)
        XCTAssertEqual(posted[0].location.y, expectedY, accuracy: 0.5)

        // Wheel with hasCoords=false falls back to lastPointerLocation
        session.handleDirect(Self.makeWheelFrame(
            mods: 0x00,
            isPixel: false,
            hasCoords: false,
            x: 0,
            y: 0,
            dx: 0,
            dy: 5
        ))
        XCTAssertEqual(posted.count, 2)
        XCTAssertEqual(posted[1].type, .scrollWheel)
        XCTAssertEqual(posted[1].location.x, expectedX, accuracy: 0.5)
        XCTAssertEqual(posted[1].location.y, expectedY, accuracy: 0.5)
    }

    private static func makeKeyFrame(down: Bool, mods: UInt8 = 0, isRepeat: Bool = false, code: String) -> Data {
        let codeBytes = Array(code.utf8)
        return Data([down ? 0x05 : 0x06, mods, isRepeat ? 0x01 : 0x00, UInt8(codeBytes.count)] + codeBytes)
    }

    @MainActor
    func testArrowKeyPreservesNativeClassificationFlags() {
        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: CGRect(x: 0, y: 0, width: 1001, height: 1001)) {
            posted.append($0)
        }

        let arrows: [(code: String, keyCode: Int64)] = [
            ("ArrowLeft", 0x7B),
            ("ArrowRight", 0x7C),
            ("ArrowDown", 0x7D),
            ("ArrowUp", 0x7E),
        ]
        let ctrlArrowFlags: CGEventFlags = [.maskControl, .maskNumericPad, .maskSecondaryFn]

        for arrow in arrows {
            posted.removeAll()
            session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x02, code: arrow.code))
            session.handleDirect(Self.makeKeyFrame(down: false, mods: 0x02, code: arrow.code))
            XCTAssertEqual(posted.count, 2)
            XCTAssertEqual(posted[0].type, .keyDown)
            XCTAssertEqual(posted[1].type, .keyUp)
            XCTAssertEqual(posted[0].getIntegerValueField(.keyboardEventKeycode), arrow.keyCode)
            XCTAssertEqual(posted[1].getIntegerValueField(.keyboardEventKeycode), arrow.keyCode)
            XCTAssertEqual(posted[0].flags, ctrlArrowFlags)
            XCTAssertEqual(posted[1].flags, ctrlArrowFlags)
        }

        posted.removeAll()
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x00, code: "ArrowLeft"))
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x03, code: "ArrowRight"))
        XCTAssertEqual(posted.count, 2)
        XCTAssertEqual(posted[0].flags, [.maskNumericPad, .maskSecondaryFn])
        XCTAssertEqual(posted[1].flags, [.maskShift, .maskControl, .maskNumericPad, .maskSecondaryFn])
    }

    @MainActor
    func testKeyClassificationOrdinaryModifiersAndUntrustedBits() {
        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: CGRect(x: 0, y: 0, width: 1001, height: 1001)) {
            posted.append($0)
        }

        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x00, code: "KeyA"))
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x02, code: "KeyA"))
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x00, code: "F11"))
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x00, code: "Numpad0"))
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x00, code: "Insert"))
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0xE0, code: "KeyA"))

        XCTAssertEqual(posted.count, 6)
        XCTAssertEqual(posted[0].flags, [])
        XCTAssertEqual(posted[1].flags, [.maskControl])
        XCTAssertEqual(posted[2].flags, [.maskSecondaryFn])
        XCTAssertEqual(posted[3].flags, [.maskNumericPad])
        XCTAssertEqual(posted[4].flags, [.maskHelp, .maskSecondaryFn])
        XCTAssertEqual(posted[5].flags, [])

        posted.removeAll()
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x02, code: "ControlLeft"))
        session.handleDirect(Self.makeKeyFrame(down: false, mods: 0x00, code: "ControlLeft"))
        session.handleDirect(Self.makeKeyFrame(down: true, mods: 0x00, code: "Fn"))
        session.handleDirect(Self.makeKeyFrame(down: false, mods: 0x00, code: "Fn"))
        XCTAssertEqual(posted.count, 4)
        XCTAssertEqual(posted[0].type, .flagsChanged)
        XCTAssertEqual(posted[0].flags, [.maskControl])
        XCTAssertEqual(posted[1].type, .flagsChanged)
        XCTAssertEqual(posted[1].flags, [])
        XCTAssertEqual(posted[2].type, .flagsChanged)
        XCTAssertEqual(posted[2].flags, [.maskSecondaryFn])
        XCTAssertEqual(posted[3].type, .flagsChanged)
        XCTAssertEqual(posted[3].flags, [])
    }

    func testPrivilegedForwardLineForwardsBinaryFrames0x01Through0x08Directly() throws {
        let frames: [Data] = [
            Self.makeMoveFrame(mods: 0x05, x: 0x8000, y: 0x4000, seq: 101),
            Self.makeButtonFrame(down: true, mods: 0x08, button: 0, x: 0x4000, y: 0xC000, seq: 102),
            Self.makeButtonFrame(down: false, mods: 0x00, button: 0, x: 0x6000, y: 0xC000, seq: 104),
            Self.makeWheelFrame(mods: 0x02, isPixel: true, hasCoords: true, x: 0x8000, y: 0x4000, dx: -12.5, dy: 3.25),
            Self.makeKeyFrame(down: true, mods: 0x09, isRepeat: true, code: "KeyA"),
            Self.makeKeyFrame(down: false, mods: 0x00, isRepeat: false, code: "Enter"),
            Self.makeTextFrame("hello 世界"),
            Self.makeMagnifyFrame(phase: 0, hasPos: true, x: 0x8000, y: 0x4000, amount: 0.0),
        ]

        for frame in frames {
            let line = try XCTUnwrap(PrivilegedInputClient.buildForwardLine(sessionID: "s1", display: 1, data: frame))
            XCTAssertTrue(line.hasSuffix("\n"))
            let outer = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(line.utf8)) as? [String: Any])
            XCTAssertEqual(outer["session"] as? String, "s1")
            XCTAssertEqual((outer["display"] as? NSNumber)?.uint32Value, 1)
            XCTAssertNil(outer["payload"])
            let b64 = try XCTUnwrap(outer["payloadB64"] as? String)
            XCTAssertEqual(Data(base64Encoded: b64), frame)
        }

        XCTAssertNil(PrivilegedInputClient.buildForwardLine(sessionID: "s1", display: 1, data: Data()))
        XCTAssertNil(PrivilegedInputClient.buildForwardLine(sessionID: "s1", display: 1, data: Data([0x09, 0x00])))
        XCTAssertNil(PrivilegedInputClient.buildForwardLine(
            sessionID: "s1",
            display: 1,
            data: Data(#"{"type":"key","action":"down","code":"KeyA"}"#.utf8)
        ))
    }

    @MainActor
    func testSideMouseButtonsBinaryDragAndRelease() {
        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: CGRect(x: 0, y: 0, width: 1001, height: 1001)) {
            posted.append($0)
        }

        for button: UInt8 in [3, 4] {
            posted.removeAll()
            session.handleDirect(Self.makeButtonFrame(down: true, button: button, x: 0x8000, y: 0x8000, seq: 0))
            session.handleDirect(Self.makeMoveFrame(x: 0x9000, y: 0x9000, seq: 0))
            session.handleDirect(Self.makeButtonFrame(down: false, button: button, x: 0x9000, y: 0x9000, seq: 0))
            XCTAssertEqual(posted.count, 3)
            XCTAssertEqual(posted[0].type, .otherMouseDown)
            XCTAssertEqual(posted[0].getIntegerValueField(.mouseEventButtonNumber), Int64(button))
            XCTAssertEqual(posted[1].type, .otherMouseDragged)
            XCTAssertEqual(posted[1].getIntegerValueField(.mouseEventButtonNumber), Int64(button))
            XCTAssertEqual(posted[2].type, .otherMouseUp)
            XCTAssertEqual(posted[2].getIntegerValueField(.mouseEventButtonNumber), Int64(button))
        }

        posted.removeAll()
        session.handleDirect(Self.makeButtonFrame(down: true, button: 5, x: 0x8000, y: 0x8000, seq: 0))
        XCTAssertTrue(posted.isEmpty)

        session.handleDirect(Self.makeButtonFrame(down: true, button: 3, x: 0x8000, y: 0x8000, seq: 0))
        session.handleDirect(Self.makeButtonFrame(down: true, button: 4, x: 0x8000, y: 0x8000, seq: 0))
        posted.removeAll()
        session.releaseHeld()
        XCTAssertEqual(posted.count, 2)
        XCTAssertEqual(posted[0].type, .otherMouseUp)
        XCTAssertEqual(posted[0].getIntegerValueField(.mouseEventButtonNumber), 3)
        XCTAssertEqual(posted[1].type, .otherMouseUp)
        XCTAssertEqual(posted[1].getIntegerValueField(.mouseEventButtonNumber), 4)
    }

    @MainActor
    func testResolvePointerMoveEdgeSnappingAndDeltas() {
        let bounds = CGRect(x: 100, y: 50, width: 1440, height: 900)

        let interior = PlatformInputSession.resolvePointerMove(
            point: CGPoint(x: 520, y: 310),
            normalizedX: (520 - bounds.minX) / (bounds.width - 1),
            normalizedY: (310 - bounds.minY) / (bounds.height - 1),
            previous: CGPoint(x: 500, y: 300),
            bounds: bounds
        )
        XCTAssertEqual(interior.point, CGPoint(x: 520, y: 310))
        XCTAssertEqual(interior.deltaX, 20)
        XCTAssertEqual(interior.deltaY, 10)

        let bottom = PlatformInputSession.resolvePointerMove(
            point: CGPoint(x: 520, y: bounds.maxY - 1),
            normalizedX: 0.5,
            normalizedY: 1.0,
            previous: CGPoint(x: 520, y: bounds.maxY - 1),
            bounds: bounds
        )
        XCTAssertEqual(bottom.point, CGPoint(x: 520, y: bounds.maxY - 1))
        XCTAssertEqual(bottom.deltaX, 0)
        XCTAssertEqual(bottom.deltaY, 4)

        let left = PlatformInputSession.resolvePointerMove(
            point: CGPoint(x: bounds.minX, y: 400),
            normalizedX: 0.0,
            normalizedY: 0.5,
            previous: CGPoint(x: bounds.minX, y: 400),
            bounds: bounds
        )
        XCTAssertEqual(left.point, CGPoint(x: bounds.minX, y: 400))
        XCTAssertEqual(left.deltaX, -4)
        XCTAssertEqual(left.deltaY, 0)

        let right = PlatformInputSession.resolvePointerMove(
            point: CGPoint(x: bounds.maxX - 1, y: 400),
            normalizedX: 1.0,
            normalizedY: 0.5,
            previous: CGPoint(x: bounds.maxX - 1, y: 400),
            bounds: bounds
        )
        XCTAssertEqual(right.point, CGPoint(x: bounds.maxX - 1, y: 400))
        XCTAssertEqual(right.deltaX, 4)
        XCTAssertEqual(right.deltaY, 0)

        let inwardFromLeft = PlatformInputSession.resolvePointerMove(
            point: CGPoint(x: bounds.minX + 1.4, y: 400),
            normalizedX: 1.4 / (bounds.width - 1),
            normalizedY: 0.5,
            previous: CGPoint(x: bounds.minX, y: 400),
            bounds: bounds
        )
        XCTAssertEqual(inwardFromLeft.point, CGPoint(x: bounds.minX + 1.4, y: 400))
        XCTAssertEqual(inwardFromLeft.deltaX, 1)
        XCTAssertEqual(inwardFromLeft.deltaY, 0)

        let inwardFromBottom = PlatformInputSession.resolvePointerMove(
            point: CGPoint(x: 520, y: bounds.maxY - 2),
            normalizedX: 0.5,
            normalizedY: (bounds.height - 2) / (bounds.height - 1),
            previous: CGPoint(x: 520, y: bounds.maxY - 1),
            bounds: bounds
        )
        XCTAssertEqual(inwardFromBottom.point, CGPoint(x: 520, y: bounds.maxY - 2))
        XCTAssertEqual(inwardFromBottom.deltaX, 0)
        XCTAssertEqual(inwardFromBottom.deltaY, -1)

        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: bounds) { posted.append($0) }
        session.handleDirect(Self.makeMoveFrame(x: 0x8000, y: 0xFFFF, seq: 1))
        session.handleDirect(Self.makeMoveFrame(x: 0x8000, y: 0xFFFF, seq: 2))
        XCTAssertEqual(posted.count, 2)
        XCTAssertEqual(posted[1].type, .mouseMoved)
        XCTAssertEqual(posted[1].location.y, bounds.maxY - 1, accuracy: 0.01)
        XCTAssertEqual(posted[1].getIntegerValueField(.mouseEventDeltaY), 4)
    }

    @MainActor
    func testContextMenuAndIntlHashKeyCodeMapping() {
        var posted: [CGEvent] = []
        let session = PlatformInputSession(bounds: CGRect(x: 0, y: 0, width: 1001, height: 1001)) {
            posted.append($0)
        }
        for (code, expected) in [("ContextMenu", Int64(0x6E)), ("IntlHash", Int64(0x2A)), ("Backslash", Int64(0x2A))] {
            posted.removeAll()
            session.handleDirect(Self.makeKeyFrame(down: true, code: code))
            session.handleDirect(Self.makeKeyFrame(down: false, code: code))
            XCTAssertEqual(posted.count, 2)
            XCTAssertEqual(posted[0].type, .keyDown)
            XCTAssertEqual(posted[1].type, .keyUp)
            XCTAssertEqual(posted[0].getIntegerValueField(.keyboardEventKeycode), expected)
            XCTAssertEqual(posted[1].getIntegerValueField(.keyboardEventKeycode), expected)
        }
    }
}
