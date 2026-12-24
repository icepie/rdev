import AppKit
import CoreGraphics
import Foundation
import XCTest
@testable import TailRemote

final class NativeFileDragTests: XCTestCase {
    func testRunEventSequenceAlwaysPostsMouseUpWhenSessionFailsToStart() async {
        let geom = NativeFileDrag.computeDragGeometry(
            normX: 0.5,
            normY: 0.5,
            displayBounds: CGRect(x: 0, y: 0, width: 1000, height: 800),
            primaryDisplayHeight: 800,
            steps: 3
        )
        var postedTypes: [CGEventType] = []

        let outcome = await NativeFileDrag.runEventSequence(
            geometry: geom,
            postMouseEvent: { type, _, _ in
                postedTypes.append(type)
                return true
            },
            waitForSessionStart: { false },
            waitForSessionEnd: { .copy },
            stepDelayMs: 0,
            settleBeforeDownMs: 0,
            hoverBeforeUpMs: 0
        )

        XCTAssertEqual(outcome, .rejected)
        XCTAssertEqual(postedTypes, [.mouseMoved, .leftMouseDown, .leftMouseUp])
    }

    @MainActor
    func testRunEventSequenceCancellationAfterMouseDownPostsMouseUpAndAborts() async {
        let geom = NativeFileDrag.computeDragGeometry(
            normX: 0.5,
            normY: 0.5,
            displayBounds: CGRect(x: 0, y: 0, width: 1000, height: 800),
            primaryDisplayHeight: 800,
            steps: 4
        )
        var postedEvents: [(CGEventType, CGPoint)] = []
        var timeline: [String] = []
        var startedDragCont: CheckedContinuation<Void, Never>?

        let task = Task { @MainActor in
            await NativeFileDrag.runEventSequence(
                geometry: geom,
                postMouseEvent: { type, point, _ in
                    postedEvents.append((type, point))
                    if type == .leftMouseDown { timeline.append("mouseDown") }
                    if type == .leftMouseUp { timeline.append("mouseUp") }
                    if type == .leftMouseDragged, let cont = startedDragCont {
                        startedDragCont = nil
                        cont.resume()
                    }
                    return true
                },
                postCancelKey: {
                    timeline.append("escape")
                },
                waitForSessionStart: { true },
                waitForSessionEnd: { .copy },
                stepDelayMs: 60,
                settleBeforeDownMs: 0,
                hoverBeforeUpMs: 60
            )
        }

        await withCheckedContinuation { cont in
            startedDragCont = cont
        }
        task.cancel()
        let outcome = await task.value

        XCTAssertEqual(outcome, .cancelled)
        XCTAssertTrue(postedEvents.contains { $0.0 == .leftMouseDown })
        let upEvents = postedEvents.filter { $0.0 == .leftMouseUp }
        XCTAssertEqual(upEvents.count, 1, "Must post exactly one leftMouseUp to avoid stuck mouse button")
        XCTAssertEqual(upEvents.first?.1, geom.startCG, "Cancelled drag should release at safe startCG, not targetCG")
        XCTAssertEqual(timeline, ["mouseDown", "escape", "mouseUp"], "Escape cancel key must be posted strictly before leftMouseUp")
    }

    @MainActor
    func testRunEventSequenceFailedMouseUpAtTargetRetriesReleaseAtStartCG() async {
        let geom = NativeFileDrag.computeDragGeometry(
            normX: 0.5,
            normY: 0.5,
            displayBounds: CGRect(x: 0, y: 0, width: 1000, height: 800),
            primaryDisplayHeight: 800,
            steps: 2
        )
        var mouseUpAttempts: [CGPoint] = []

        let outcome = await NativeFileDrag.runEventSequence(
            geometry: geom,
            postMouseEvent: { type, point, _ in
                if type == .leftMouseUp {
                    mouseUpAttempts.append(point)
                    return point == geom.startCG
                }
                return true
            },
            waitForSessionStart: { true },
            waitForSessionEnd: { .copy },
            stepDelayMs: 0,
            settleBeforeDownMs: 0,
            hoverBeforeUpMs: 0
        )

        XCTAssertEqual(outcome, .indeterminate)
        XCTAssertEqual(mouseUpAttempts, [geom.targetCG, geom.startCG])
    }
}
