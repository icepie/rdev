import Foundation
import XCTest
@testable import TailRemote

final class BinaryControlFrameTests: XCTestCase {
    private static func assertTruncatedFails(_ frame: Data, minValidLength: Int, file: StaticString = #filePath, line: UInt = #line) {
        for length in 0..<minValidLength {
            XCTAssertNil(
                BinaryControlFrame.decode(frame.prefix(length)),
                "Expected nil for truncated length \(length)/\(frame.count)",
                file: file,
                line: line
            )
        }
    }

    func testCursorEmbeddedWireContract() {
        let off = BinaryControlFrame.encodeCursorEmbedded(false)
        XCTAssertEqual(Array(off), [0x10, 0x00])
        XCTAssertEqual(BinaryControlFrame.decode(off), .cursorEmbedded(false))

        let on = BinaryControlFrame.encodeCursorEmbedded(true)
        XCTAssertEqual(Array(on), [0x10, 0x01])
        XCTAssertEqual(BinaryControlFrame.decode(on), .cursorEmbedded(true))

        Self.assertTruncatedFails(on, minValidLength: 2)
    }

    func testCursorShapeWireContract() {
        let frame = BinaryControlFrame.encodeCursorShape("pointer")
        XCTAssertEqual(Array(frame), [0x11, 7] + Array("pointer".utf8))
        XCTAssertEqual(BinaryControlFrame.decode(frame), .cursorShape("pointer"))

        Self.assertTruncatedFails(frame, minValidLength: frame.count)
        XCTAssertNil(BinaryControlFrame.decode(Data([0x11, 2, 0xFF, 0xFE])))
    }

    func testClipboardTextWireContract() {
        let sample = "Hello 世界 😀"
        let utf8 = Array(sample.utf8)
        let frame = BinaryControlFrame.encodeClipboardText(sample)
        XCTAssertEqual(frame.count, 6 + utf8.count)
        XCTAssertEqual(frame[0], 0x12)
        XCTAssertEqual(frame[1], 0x00)
        XCTAssertEqual(
            UInt32(frame[2]) | (UInt32(frame[3]) << 8) | (UInt32(frame[4]) << 16) | (UInt32(frame[5]) << 24),
            UInt32(utf8.count)
        )
        XCTAssertEqual(Array(frame.dropFirst(6)), utf8)
        XCTAssertEqual(BinaryControlFrame.decode(frame), .clipboardText(fetch: false, text: sample))
        Self.assertTruncatedFails(frame, minValidLength: frame.count)
        XCTAssertNil(BinaryControlFrame.decode(Data([0x12, 0x00, 0x02, 0x00, 0x00, 0x00, 0xFF, 0xFE])))

        let fetchFrame = BinaryControlFrame.encodeClipboardTextFetch()
        XCTAssertEqual(Array(fetchFrame), [0x12, 0x01, 0x00, 0x00, 0x00, 0x00])
        XCTAssertEqual(BinaryControlFrame.decode(fetchFrame), .clipboardText(fetch: true, text: ""))
        Self.assertTruncatedFails(fetchFrame, minValidLength: 6)
    }

    func testClipboardFileWireContract() throws {
        XCTAssertNil(BinaryControlFrame.encodeClipboardFiles([]))

        let largeSize: UInt64 = 0x0000_0001_2345_6789
        let records = [
            BinaryControlFrame.ClipboardFileRecord(size: largeSize, token: "tok-1", name: "报告.pdf"),
            BinaryControlFrame.ClipboardFileRecord(size: 42, token: "tok-2", name: "two.bin"),
        ]
        let frame = try XCTUnwrap(BinaryControlFrame.encodeClipboardFiles(records))
        XCTAssertEqual(frame[0], 0x13)
        XCTAssertEqual(frame[1], 0x02)
        XCTAssertEqual(frame[2], 0x00)
        XCTAssertEqual(BinaryControlFrame.decode(frame), .clipboardFile(records))

        Self.assertTruncatedFails(frame, minValidLength: frame.count)
        XCTAssertNil(BinaryControlFrame.decode(Data([0x13, 0x00, 0x00])))

        let overflow = (0..<40).map { i in
            BinaryControlFrame.ClipboardFileRecord(size: UInt64(i + 1), token: "t\(i)", name: "f\(i).txt")
        }
        let capped = try XCTUnwrap(BinaryControlFrame.encodeClipboardFiles(overflow))
        guard case .clipboardFile(let decodedCapped) = BinaryControlFrame.decode(capped) else {
            return XCTFail("Expected clipboardFile")
        }
        XCTAssertEqual(decodedCapped.count, 32)
        XCTAssertEqual(decodedCapped.first?.name, "f0.txt")
        XCTAssertEqual(decodedCapped.last?.name, "f31.txt")
    }

    func testSASResultAndClipboardRichWireContract() {
        let sasOK = BinaryControlFrame.encodeSASResult(true)
        XCTAssertEqual(Array(sasOK), [0x14, 0x01])
        XCTAssertEqual(BinaryControlFrame.decode(sasOK), .sasResult(true))
        Self.assertTruncatedFails(sasOK, minValidLength: 2)

        let rich = BinaryControlFrame.encodeClipboardRich()
        XCTAssertEqual(Array(rich), [0x15])
        XCTAssertEqual(BinaryControlFrame.decode(rich), .clipboardRich)
    }

    func testHostUpdateWireContract() throws {
        let stateMap: [(String, UInt8)] = [
            ("idle", 0),
            ("checking", 1),
            ("available", 2),
            ("downloading", 3),
            ("verifying", 4),
            ("installing", 5),
            ("error", 6),
        ]
        for (state, code) in stateMap {
            let payload: [String: Any] = [
                "state": state,
                "progress": state == "downloading" ? 0.67 : 0.0,
                "available": "2.5.0",
                "error": state == "error" ? "network timeout" : "",
                "notes": "Bug fixes",
            ]
            let frame = try XCTUnwrap(BinaryControlFrame.encodeHostUpdate(from: payload))
            XCTAssertEqual(frame[0], 0x16)
            XCTAssertEqual(frame[1], code)
            let expectedPct: UInt8 = state == "downloading" ? 67 : 0
            XCTAssertEqual(frame[2], expectedPct)
            XCTAssertEqual(
                BinaryControlFrame.decode(frame),
                .hostUpdate(
                    stateCode: code,
                    progressPct: expectedPct,
                    available: "2.5.0",
                    error: state == "error" ? "network timeout" : "",
                    notes: "Bug fixes"
                )
            )
            Self.assertTruncatedFails(frame, minValidLength: frame.count)
        }

        XCTAssertNil(BinaryControlFrame.encodeHostUpdate(from: ["state": "unknown"]))
        XCTAssertNil(BinaryControlFrame.encodeHostUpdate(stateCode: 7, available: "", error: ""))
        XCTAssertNil(BinaryControlFrame.decode(Data([0x16, 0x07, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00])))
        XCTAssertNil(BinaryControlFrame.decode(Data()))
        XCTAssertNil(BinaryControlFrame.decode(Data([0x0F, 0x01])))
        XCTAssertNil(BinaryControlFrame.decode(Data([0x17, 0x01])))
        XCTAssertNil(BinaryControlFrame.decode(Data("{\"type\":\"cursor-shape\"}".utf8)))
    }
}
