import AppKit
import XCTest
@testable import TailRemote

final class CursorShapeTests: XCTestCase {
    @MainActor
    func testAllKnownSystemCursorsHaveDistinctDeterministicFingerprintsAndExpectedCSSNames() {
        _ = NSApplication.shared

        let cases: [(String, NSCursor, String)] = [
            ("arrow", .arrow, "default"),
            ("iBeam", .iBeam, "text"),
            ("iBeamCursorForVerticalLayout", .iBeamCursorForVerticalLayout, "text"),
            ("pointingHand", .pointingHand, "pointer"),
            ("openHand", .openHand, "grab"),
            ("closedHand", .closedHand, "grabbing"),
            ("resizeLeftRight", .resizeLeftRight, "ew-resize"),
            ("resizeLeft", .resizeLeft, "ew-resize"),
            ("resizeRight", .resizeRight, "ew-resize"),
            ("resizeUpDown", .resizeUpDown, "ns-resize"),
            ("resizeUp", .resizeUp, "ns-resize"),
            ("resizeDown", .resizeDown, "ns-resize"),
            ("crosshair", .crosshair, "crosshair"),
            ("operationNotAllowed", .operationNotAllowed, "not-allowed"),
        ]

        var seenFingerprints: Set<UInt64> = []
        for (label, cursor, expectedCSS) in cases {
            let first = MediaEngine.cursorFingerprint(cursor)
            let second = MediaEngine.cursorFingerprint(cursor)
            XCTAssertNotNil(first, "Expected non-nil fingerprint for \(label)")
            XCTAssertEqual(first, second, "Expected deterministic fingerprint for \(label)")
            if let fp = first {
                XCTAssertTrue(seenFingerprints.insert(fp).inserted, "Expected distinct fingerprint for \(label)")
            }
            XCTAssertEqual(MediaEngine.cursorShape(for: cursor), expectedCSS, "Unexpected CSS shape for \(label)")
        }

        XCTAssertEqual(seenFingerprints.count, cases.count)
    }
}
