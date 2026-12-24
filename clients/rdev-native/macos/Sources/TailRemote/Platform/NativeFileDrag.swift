import AppKit
import Carbon
import CoreGraphics
import Foundation

/// Injects a native macOS file drag-and-drop session via AppKit `NSDraggingSession`
/// without modifying `NSPasteboard.general`.
@MainActor
final class NativeFileDrag {
    enum DropOutcome: Sendable, Equatable {
        case dropped
        case rejected
        case cancelled
        case indeterminate
    }

    struct ExecutionResult {
        let outcome: DropOutcome
        /// Optional hook invoked to register a callback when an `.indeterminate` live OS drag session finally ends.
        let onSessionSettled: ((@escaping @MainActor () -> Void) -> Void)?

        init(outcome: DropOutcome, onSessionSettled: ((@escaping @MainActor () -> Void) -> Void)? = nil) {
            self.outcome = outcome
            self.onSessionSettled = onSessionSettled
        }
    }

    struct DragGeometry: Sendable, Equatable {
        let targetCG: CGPoint
        let startCG: CGPoint
        let dragStepsCG: [CGPoint]
        let panelFrameNS: NSRect
    }

    typealias DragExecutor = @MainActor (_ urls: [URL], _ geometry: DragGeometry, _ timeoutSeconds: TimeInterval) async -> ExecutionResult

    private let hasPostEventAccess: () -> Bool
    private let displayBoundsProvider: (CGDirectDisplayID) -> CGRect
    private let primaryDisplayHeightProvider: () -> CGFloat
    private let timeoutSeconds: TimeInterval
    private let executor: DragExecutor

    private var inFlight = false
    private var nextWaiterID: UInt64 = 0
    private var waiters: [(id: UInt64, continuation: CheckedContinuation<Bool, Never>)] = []

    init(
        hasPostEventAccess: @escaping () -> Bool = { CGPreflightPostEventAccess() },
        displayBoundsProvider: @escaping (CGDirectDisplayID) -> CGRect = { CGDisplayBounds($0) },
        primaryDisplayHeightProvider: @escaping () -> CGFloat = { CGDisplayBounds(CGMainDisplayID()).height },
        timeoutSeconds: TimeInterval = 1.5,
        executor: DragExecutor? = nil
    ) {
        self.hasPostEventAccess = hasPostEventAccess
        self.displayBoundsProvider = displayBoundsProvider
        self.primaryDisplayHeightProvider = primaryDisplayHeightProvider
        self.timeoutSeconds = timeoutSeconds
        self.executor = executor ?? { urls, geometry, timeout in
            await Self.runLiveDrag(urls: urls, geometry: geometry, timeoutSeconds: timeout)
        }
    }

    /// Computes clamped CG target/start/step coordinates and AppKit panel frame for a drag
    /// targeting normalized `(normX, normY)` within `displayBounds`.
    nonisolated static func computeDragGeometry(
        normX: Double,
        normY: Double,
        displayBounds: CGRect,
        primaryDisplayHeight: CGFloat,
        steps: Int = 6,
        startOffset: CGFloat = 24,
        panelSize: CGFloat = 12
    ) -> DragGeometry {
        guard displayBounds.width > 0, displayBounds.height > 0 else {
            return DragGeometry(
                targetCG: .zero,
                startCG: .zero,
                dragStepsCG: [.zero],
                panelFrameNS: NSRect(x: 0, y: 0, width: panelSize, height: panelSize)
            )
        }

        let cx = max(0.0, min(1.0, normX))
        let cy = max(0.0, min(1.0, normY))

        let rawTargetX = displayBounds.origin.x + CGFloat(cx) * displayBounds.width
        let rawTargetY = displayBounds.origin.y + CGFloat(cy) * displayBounds.height

        let targetX: CGFloat
        if displayBounds.width > 2 {
            targetX = max(displayBounds.minX + 1, min(displayBounds.maxX - 1, rawTargetX))
        } else {
            targetX = displayBounds.midX
        }

        let targetY: CGFloat
        if displayBounds.height > 2 {
            targetY = max(displayBounds.minY + 1, min(displayBounds.maxY - 1, rawTargetY))
        } else {
            targetY = displayBounds.midY
        }

        let targetCG = CGPoint(x: targetX, y: targetY)
        let margin = max(panelSize / 2.0, 2.0)

        let startX: CGFloat
        if displayBounds.width <= 2 * margin {
            startX = displayBounds.midX
        } else {
            let candidateX = (targetCG.x - displayBounds.minX >= startOffset + margin)
                ? (targetCG.x - startOffset)
                : (targetCG.x + startOffset)
            startX = max(displayBounds.minX + margin, min(displayBounds.maxX - margin, candidateX))
        }

        let startY: CGFloat
        if displayBounds.height <= 2 * margin {
            startY = displayBounds.midY
        } else {
            let candidateY = (targetCG.y - displayBounds.minY >= startOffset + margin)
                ? (targetCG.y - startOffset)
                : (targetCG.y + startOffset)
            startY = max(displayBounds.minY + margin, min(displayBounds.maxY - margin, candidateY))
        }

        let startCG = CGPoint(x: startX, y: startY)
        let stepCount = max(1, steps)
        var dragSteps: [CGPoint] = []
        dragSteps.reserveCapacity(stepCount)
        for i in 1...stepCount {
            let t = CGFloat(i) / CGFloat(stepCount)
            let sx = startCG.x + (targetCG.x - startCG.x) * t
            let sy = startCG.y + (targetCG.y - startCG.y) * t
            dragSteps.append(CGPoint(x: sx, y: sy))
        }

        let nsStartY = primaryDisplayHeight - startCG.y
        let panelFrameNS = NSRect(
            x: startCG.x - panelSize / 2.0,
            y: nsStartY - panelSize / 2.0,
            width: panelSize,
            height: panelSize
        )

        return DragGeometry(
            targetCG: targetCG,
            startCG: startCG,
            dragStepsCG: dragSteps,
            panelFrameNS: panelFrameNS
        )
    }

    private func acquireSlot() async -> Bool {
        if Task.isCancelled { return false }
        if !inFlight {
            inFlight = true
            return true
        }
        nextWaiterID &+= 1
        let waiterID = nextWaiterID
        let acquired = await withTaskCancellationHandler {
            await withCheckedContinuation { (continuation: CheckedContinuation<Bool, Never>) in
                if Task.isCancelled {
                    continuation.resume(returning: false)
                    return
                }
                if !self.inFlight {
                    self.inFlight = true
                    continuation.resume(returning: true)
                    return
                }
                self.waiters.append((id: waiterID, continuation: continuation))
            }
        } onCancel: {
            Task { @MainActor [weak self] in
                self?.cancelWaiter(id: waiterID)
            }
        }
        guard acquired else { return false }
        if Task.isCancelled {
            releaseSlot()
            return false
        }
        return true
    }

    private func cancelWaiter(id: UInt64) {
        guard let idx = waiters.firstIndex(where: { $0.id == id }) else { return }
        let waiter = waiters.remove(at: idx)
        waiter.continuation.resume(returning: false)
    }

    private func releaseSlot() {
        if waiters.isEmpty {
            inFlight = false
        } else {
            let next = waiters.removeFirst()
            next.continuation.resume(returning: true)
        }
    }

    /// Attempts a native file drag-and-drop onto normalized `(normX, normY)` on `displayID`,
    /// running `fallback` inside the same FIFO slot ONLY when the drag is definitively `.rejected`.
    func performDropWithFallback(
        urls: [URL],
        at normX: Double,
        normY: Double,
        displayID: CGDirectDisplayID,
        fallback: @escaping @MainActor () async -> Bool
    ) async -> (dropped: Bool, pasted: Bool, cancelled: Bool, pending: Bool) {
        guard !urls.isEmpty, normX.isFinite, normY.isFinite else {
            return (false, false, false, false)
        }
        guard await acquireSlot() else {
            return (false, false, true, false)
        }

        var releaseOnExit = true
        defer {
            if releaseOnExit {
                releaseSlot()
            }
        }

        if !hasPostEventAccess() {
            guard !Task.isCancelled else { return (false, false, true, false) }
            let pasted = await fallback()
            return (false, pasted, false, false)
        }

        let bounds = displayBoundsProvider(displayID)
        guard bounds.width > 0, bounds.height > 0 else {
            guard !Task.isCancelled else { return (false, false, true, false) }
            let pasted = await fallback()
            return (false, pasted, false, false)
        }

        let primaryHeight = primaryDisplayHeightProvider()
        let geometry = Self.computeDragGeometry(
            normX: normX,
            normY: normY,
            displayBounds: bounds,
            primaryDisplayHeight: primaryHeight
        )

        guard !Task.isCancelled else {
            return (false, false, true, false)
        }

        let execResult = await executor(urls, geometry, timeoutSeconds)
        switch execResult.outcome {
        case .dropped:
            return (true, true, false, false)
        case .cancelled:
            if let registerSettled = execResult.onSessionSettled {
                releaseOnExit = false
                registerSettled { [weak self] in
                    self?.releaseSlot()
                }
            }
            return (false, false, true, false)
        case .indeterminate:
            // Hold the FIFO slot until the OS drag session ends.
            if let registerSettled = execResult.onSessionSettled {
                releaseOnExit = false
                registerSettled { [weak self] in
                    self?.releaseSlot()
                }
            }
            return (false, false, false, true)
        case .rejected:
            guard !Task.isCancelled else {
                return (false, false, true, false)
            }
            let pasted = await fallback()
            return (false, pasted, false, false)
        }
    }

    /// Attempts a native file drag-and-drop without a fallback.
    /// Returns `true` only when the target accepts the drag (`outcome == .dropped`).
    func performDrop(urls: [URL], at normX: Double, normY: Double, displayID: CGDirectDisplayID) async -> Bool {
        let res = await performDropWithFallback(urls: urls, at: normX, normY: normY, displayID: displayID) {
            false
        }
        return res.dropped
    }

    /// Executes the drag event sequence with a guaranteed `leftMouseUp` whenever `leftMouseDown` was posted.
    static func runEventSequence(
        geometry: DragGeometry,
        postMouseEvent: @escaping (CGEventType, CGPoint, CGPoint?) -> Bool,
        postCancelKey: @escaping () -> Void = {},
        waitForSessionStart: @escaping () async -> Bool,
        waitForSessionEnd: @escaping () async -> NSDragOperation?,
        stepDelayMs: Int = 12,
        settleBeforeDownMs: Int = 15,
        hoverBeforeUpMs: Int = 40
    ) async -> DropOutcome {
        var mouseDownPosted = false
        var mouseUpPosted = false
        var lastCursor = geometry.startCG

        defer {
            if mouseDownPosted && !mouseUpPosted {
                if Task.isCancelled {
                    postCancelKey()
                }
                let releasePoint = (Task.isCancelled || lastCursor == geometry.targetCG) ? geometry.startCG : lastCursor
                if postMouseEvent(.leftMouseUp, releasePoint, nil) {
                    mouseUpPosted = true
                }
            }
        }

        if Task.isCancelled { return .cancelled }
        guard postMouseEvent(.mouseMoved, geometry.startCG, nil) else {
            return .rejected
        }
        if settleBeforeDownMs > 0 {
            try? await Task.sleep(for: .milliseconds(settleBeforeDownMs))
            if Task.isCancelled { return .cancelled }
        }

        guard postMouseEvent(.leftMouseDown, geometry.startCG, nil) else {
            return .rejected
        }
        mouseDownPosted = true

        let started = await waitForSessionStart()
        if Task.isCancelled { return .cancelled }
        guard started else {
            return .rejected
        }

        for step in geometry.dragStepsCG {
            if Task.isCancelled { return .cancelled }
            let prev = lastCursor
            lastCursor = step
            _ = postMouseEvent(.leftMouseDragged, step, prev)
            if stepDelayMs > 0 {
                try? await Task.sleep(for: .milliseconds(stepDelayMs))
                if Task.isCancelled { return .cancelled }
            }
        }

        if hoverBeforeUpMs > 0 {
            try? await Task.sleep(for: .milliseconds(hoverBeforeUpMs))
            if Task.isCancelled { return .cancelled }
        }

        if Task.isCancelled { return .cancelled }
        lastCursor = geometry.targetCG
        if postMouseEvent(.leftMouseUp, geometry.targetCG, nil) {
            mouseUpPosted = true
        } else {
            return .indeterminate
        }

        guard let operation = await waitForSessionEnd() else {
            return .indeterminate
        }
        return operation.isEmpty ? .rejected : .dropped
    }

    nonisolated static func resolveLiveOutcome(
        sequenceOutcome: DropOutcome,
        hasStarted: Bool,
        hasEnded: Bool
    ) -> DropOutcome {
        if hasStarted && !hasEnded {
            return sequenceOutcome == .cancelled ? .cancelled : .indeterminate
        }
        return sequenceOutcome
    }

    private static func runLiveDrag(
        urls: [URL],
        geometry: DragGeometry,
        timeoutSeconds: TimeInterval
    ) async -> ExecutionResult {
        let panel = NonActivatingDragPanel(
            contentRect: geometry.panelFrameNS,
            styleMask: [.borderless, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = false
        panel.level = .statusBar
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        panel.isReleasedWhenClosed = false
        panel.ignoresMouseEvents = false

        let sessionState = DragSessionState()
        let sourceView = DragSourceView(
            frame: NSRect(origin: .zero, size: geometry.panelFrameNS.size),
            urls: urls,
            onSessionStarted: {
                sessionState.markStarted()
            },
            onSessionEnded: { operation in
                sessionState.markEnded(operation)
            }
        )
        panel.contentView = sourceView
        panel.orderFrontRegardless()

        let teardownPanel: @MainActor () -> Void = {
            sourceView.clearCallbacks()
            panel.ignoresMouseEvents = true
            panel.orderOut(nil)
            panel.close()
        }

        let source = CGEventSource(stateID: .privateState) ?? CGEventSource(stateID: .hidSystemState)
        guard let fallbackReleaseUp = CGEvent(
            mouseEventSource: source,
            mouseType: .leftMouseUp,
            mouseCursorPosition: geometry.startCG,
            mouseButton: .left
        ) else {
            teardownPanel()
            return ExecutionResult(outcome: .rejected)
        }
        fallbackReleaseUp.setIntegerValueField(.mouseEventClickState, value: 1)

        let postEvent: (CGEventType, CGPoint, CGPoint?) -> Bool = { type, point, prev in
            if let event = CGEvent(
                mouseEventSource: source,
                mouseType: type,
                mouseCursorPosition: point,
                mouseButton: .left
            ) {
                if type == .leftMouseDown || type == .leftMouseUp {
                    event.setIntegerValueField(.mouseEventClickState, value: 1)
                }
                if type == .leftMouseDragged, let prev {
                    event.setIntegerValueField(.mouseEventDeltaX, value: Int64((point.x - prev.x).rounded()))
                    event.setIntegerValueField(.mouseEventDeltaY, value: Int64((point.y - prev.y).rounded()))
                }
                event.post(tap: .cghidEventTap)
                return true
            }
            if type == .leftMouseUp {
                fallbackReleaseUp.location = point
                fallbackReleaseUp.post(tap: .cghidEventTap)
                return true
            }
            return false
        }

        let postCancelKey: () -> Void = {
            let escKey = CGKeyCode(kVK_Escape)
            if let escDown = CGEvent(keyboardEventSource: source, virtualKey: escKey, keyDown: true) {
                escDown.post(tap: .cghidEventTap)
            }
            if let escUp = CGEvent(keyboardEventSource: source, virtualKey: escKey, keyDown: false) {
                escUp.post(tap: .cghidEventTap)
            }
        }

        let startTimeout = min(0.35, max(0.1, timeoutSeconds))
        let outcome = await runEventSequence(
            geometry: geometry,
            postMouseEvent: postEvent,
            postCancelKey: postCancelKey,
            waitForSessionStart: {
                await sessionState.waitForStart(timeoutSeconds: startTimeout)
            },
            waitForSessionEnd: {
                await sessionState.waitForEnd(timeoutSeconds: timeoutSeconds)
            }
        )

        let effectiveOutcome = Self.resolveLiveOutcome(
            sequenceOutcome: outcome,
            hasStarted: sessionState.hasStarted,
            hasEnded: sessionState.hasEnded
        )
        if sessionState.hasStarted && !sessionState.hasEnded {
            // Keep sourceView/panel alive (hidden & ignoring events) and hold the FIFO slot
            // until draggingSession(_:endedAt:operation:) actually fires.
            return ExecutionResult(outcome: effectiveOutcome) { onSettled in
                sessionState.registerLateEndHandler {
                    teardownPanel()
                    onSettled()
                }
            }
        }

        teardownPanel()
        return ExecutionResult(outcome: effectiveOutcome)
    }
}

private final class NonActivatingDragPanel: NSPanel {
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
}

@MainActor
private final class DragSessionState {
    private var started = false
    private var startWaiter: CheckedContinuation<Bool, Never>?
    private var startTimeoutTask: Task<Void, Never>?

    private var endedOperation: NSDragOperation?
    private var endWaiter: CheckedContinuation<NSDragOperation?, Never>?
    private var endTimeoutTask: Task<Void, Never>?
    private var lateEndHandlers: [@MainActor () -> Void] = []

    var hasStarted: Bool { started }
    var hasEnded: Bool { endedOperation != nil }

    func markStarted() {
        guard !started else { return }
        started = true
        startTimeoutTask?.cancel()
        startTimeoutTask = nil
        if let waiter = startWaiter {
            startWaiter = nil
            waiter.resume(returning: true)
        }
    }

    func markEnded(_ operation: NSDragOperation) {
        guard endedOperation == nil else { return }
        endedOperation = operation
        endTimeoutTask?.cancel()
        endTimeoutTask = nil
        if let waiter = endWaiter {
            endWaiter = nil
            waiter.resume(returning: operation)
        }
        if !lateEndHandlers.isEmpty {
            let handlers = lateEndHandlers
            lateEndHandlers.removeAll()
            for handler in handlers {
                handler()
            }
        }
    }

    func registerLateEndHandler(_ handler: @escaping @MainActor () -> Void) {
        if endedOperation != nil {
            handler()
        } else {
            lateEndHandlers.append(handler)
        }
    }

    func waitForStart(timeoutSeconds: TimeInterval) async -> Bool {
        if started { return true }
        return await withCheckedContinuation { continuation in
            if started {
                continuation.resume(returning: true)
                return
            }
            startWaiter = continuation
            let nanos = UInt64(max(0.01, timeoutSeconds) * 1_000_000_000)
            startTimeoutTask = Task { @MainActor [weak self] in
                try? await Task.sleep(nanoseconds: nanos)
                guard let self, let waiter = self.startWaiter else { return }
                self.startWaiter = nil
                self.startTimeoutTask = nil
                waiter.resume(returning: self.started)
            }
        }
    }

    func waitForEnd(timeoutSeconds: TimeInterval) async -> NSDragOperation? {
        if let op = endedOperation { return op }
        return await withCheckedContinuation { continuation in
            if let op = endedOperation {
                continuation.resume(returning: op)
                return
            }
            endWaiter = continuation
            let nanos = UInt64(max(0.01, timeoutSeconds) * 1_000_000_000)
            endTimeoutTask = Task { @MainActor [weak self] in
                try? await Task.sleep(nanoseconds: nanos)
                guard let self, let waiter = self.endWaiter else { return }
                self.endWaiter = nil
                self.endTimeoutTask = nil
                waiter.resume(returning: self.endedOperation)
            }
        }
    }
}

private final class DragSourceView: NSView, NSDraggingSource {
    private let urls: [URL]
    private var onSessionStarted: (() -> Void)?
    private var onSessionEnded: ((NSDragOperation) -> Void)?
    private var started = false
    private var ended = false

    init(
        frame: NSRect,
        urls: [URL],
        onSessionStarted: @escaping () -> Void,
        onSessionEnded: @escaping (NSDragOperation) -> Void
    ) {
        self.urls = urls
        self.onSessionStarted = onSessionStarted
        self.onSessionEnded = onSessionEnded
        super.init(frame: frame)
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func clearCallbacks() {
        onSessionStarted = nil
        onSessionEnded = nil
    }

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool {
        true
    }

    override func mouseDown(with event: NSEvent) {
        guard !started else { return }
        started = true
        let items: [NSDraggingItem] = urls.map { url in
            let item = NSDraggingItem(pasteboardWriter: url as NSURL)
            item.setDraggingFrame(NSRect(x: 0, y: 0, width: 16, height: 16), contents: nil)
            return item
        }
        let session = beginDraggingSession(with: items, event: event, source: self)
        session.animatesToStartingPositionsOnCancelOrFail = false
        session.draggingFormation = .none
        window?.ignoresMouseEvents = true
        window?.orderOut(nil)
        onSessionStarted?()
    }

    func draggingSession(
        _ session: NSDraggingSession,
        sourceOperationMaskFor context: NSDraggingContext
    ) -> NSDragOperation {
        [.copy, .generic]
    }

    func ignoreModifierKeys(for session: NSDraggingSession) -> Bool {
        true
    }

    func draggingSession(
        _ session: NSDraggingSession,
        endedAt screenPoint: NSPoint,
        operation: NSDragOperation
    ) {
        guard !ended else { return }
        ended = true
        onSessionEnded?(operation)
    }
}
