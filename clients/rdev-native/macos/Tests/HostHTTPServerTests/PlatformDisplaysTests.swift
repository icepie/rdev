import CoreGraphics
import XCTest
@testable import TailRemote

final class PlatformDisplaysTests: XCTestCase {
    @MainActor
    func testLiveCoreGraphicsDisplayEnumerationAndStableIDFallback() throws {
        let displays = PlatformDisplays()
        let rows = displays.list()
        XCTAssertFalse(rows.isEmpty)

        let mainID = CGMainDisplayID()
        XCTAssertEqual(displays.resolve("main"), mainID)
        XCTAssertEqual(rows.first?["primary"] as? Bool, true)

        for row in rows {
            let id = try XCTUnwrap(row["id"] as? String)
            XCTAssertFalse(id.isEmpty)
            let name = try XCTUnwrap(row["name"] as? String)
            XCTAssertFalse(name.isEmpty)
            XCTAssertGreaterThan(row["width"] as? Int ?? 0, 0)
            XCTAssertGreaterThan(row["height"] as? Int ?? 0, 0)
            XCTAssertGreaterThan(row["pixelWidth"] as? Int ?? 0, 0)
            XCTAssertGreaterThan(row["pixelHeight"] as? Int ?? 0, 0)
            XCTAssertNotNil(displays.resolve(id))
        }

        let unmappedID: CGDirectDisplayID = 0x7FFF_FFFE
        let unmappedStable = displays.stableID(unmappedID)
        XCTAssertFalse(unmappedStable.isEmpty)
        XCTAssertEqual(displays.stableID(unmappedID), unmappedStable)
        XCTAssertNil(displays.resolve(unmappedStable))
    }
}
