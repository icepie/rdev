import Foundation
import IOKit.pwr_mgt

/// Wakes sleeping displays on incoming remote connections and prevents idle display sleep while a viewer is connected.
@MainActor
final class PlatformPower {
    typealias ScheduleAfterOp = (_ delay: TimeInterval, _ action: @escaping @MainActor () -> Void) -> () -> Void

    private static let shared = PlatformPower()
    private static let nullAssertionID = IOPMAssertionID(kIOPMNullAssertionID)
    private static let wakeAssertionTimeout: TimeInterval = 30.0

    private let declareUserActivityOp: (IOPMUserActiveType, inout IOPMAssertionID) -> IOReturn
    private let createDisplaySleepAssertionOp: (inout IOPMAssertionID) -> IOReturn
    private let releaseAssertionOp: (IOPMAssertionID) -> IOReturn
    private let now: () -> TimeInterval
    private let scheduleAfter: ScheduleAfterOp

    private var displaySleepAssertion: IOPMAssertionID = nullAssertionID
    private var userActivityAssertion: IOPMAssertionID = nullAssertionID
    private var sessionActive = false
    private var lastUserActivityDeclareTime: TimeInterval = 0
    private var wakeReleaseDeadline: TimeInterval = 0
    private var wakeReleaseToken: UInt64 = 0
    private var cancelWakeReleaseTimer: (() -> Void)?

    /// Declares local user activity to wake a dark or sleeping display immediately.
    static func wakeDisplay(minInterval: TimeInterval = 0) {
        shared.wakeDisplay(minInterval: minInterval)
    }

    /// Holds a display-sleep prevention assertion while at least one remote viewer is active.
    static func setSessionActive(_ active: Bool) {
        shared.setSessionActive(active)
    }

    init(
        declareUserActivity: @escaping (IOPMUserActiveType, inout IOPMAssertionID) -> IOReturn = { userType, assertionID in
            IOPMAssertionDeclareUserActivity("TailRemote remote desktop session" as CFString, userType, &assertionID)
        },
        createDisplaySleepAssertion: @escaping (inout IOPMAssertionID) -> IOReturn = { assertionID in
            IOPMAssertionCreateWithName(
                kIOPMAssertionTypePreventUserIdleDisplaySleep as CFString,
                IOPMAssertionLevel(kIOPMAssertionLevelOn),
                "Active TailRemote remote desktop session" as CFString,
                &assertionID
            )
        },
        releaseAssertion: @escaping (IOPMAssertionID) -> IOReturn = IOPMAssertionRelease,
        now: @escaping () -> TimeInterval = { ProcessInfo.processInfo.systemUptime },
        scheduleAfter: @escaping ScheduleAfterOp = { delay, action in
            let workItem = DispatchWorkItem { MainActor.assumeIsolated(action) }
            DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: workItem)
            return { workItem.cancel() }
        }
    ) {
        self.declareUserActivityOp = declareUserActivity
        self.createDisplaySleepAssertionOp = createDisplaySleepAssertion
        self.releaseAssertionOp = releaseAssertion
        self.now = now
        self.scheduleAfter = scheduleAfter
    }

    func wakeDisplay(minInterval: TimeInterval = 0) {
        let currentTime = now()
        declareUserActivity(minInterval: minInterval, currentTime: currentTime)
        if !sessionActive, userActivityAssertion != Self.nullAssertionID {
            wakeReleaseDeadline = currentTime + Self.wakeAssertionTimeout
            if cancelWakeReleaseTimer == nil {
                armWakeReleaseTimer(delay: Self.wakeAssertionTimeout)
            }
        }
    }

    func setSessionActive(_ active: Bool) {
        sessionActive = active
        cancelWakeRelease()
        if active {
            if displaySleepAssertion == Self.nullAssertionID {
                var id = Self.nullAssertionID
                if createDisplaySleepAssertionOp(&id) == kIOReturnSuccess, id != Self.nullAssertionID {
                    displaySleepAssertion = id
                }
            }
            declareUserActivity(minInterval: 0, currentTime: now())
        } else {
            if displaySleepAssertion != Self.nullAssertionID {
                _ = releaseAssertionOp(displaySleepAssertion)
                displaySleepAssertion = Self.nullAssertionID
            }
            if userActivityAssertion != Self.nullAssertionID {
                _ = releaseAssertionOp(userActivityAssertion)
                userActivityAssertion = Self.nullAssertionID
            }
        }
    }

    private func declareUserActivity(minInterval: TimeInterval, currentTime: TimeInterval) {
        if minInterval > 0,
           userActivityAssertion != Self.nullAssertionID,
           (currentTime - lastUserActivityDeclareTime) < minInterval {
            return
        }
        var id = userActivityAssertion
        if declareUserActivityOp(kIOPMUserActiveLocal, &id) == kIOReturnSuccess, id != Self.nullAssertionID {
            userActivityAssertion = id
            lastUserActivityDeclareTime = currentTime
        }
    }

    private func armWakeReleaseTimer(delay: TimeInterval) {
        wakeReleaseToken &+= 1
        let token = wakeReleaseToken
        cancelWakeReleaseTimer = scheduleAfter(delay) { [weak self] in
            guard let self, token == self.wakeReleaseToken else { return }
            self.cancelWakeReleaseTimer = nil
            guard !self.sessionActive, self.userActivityAssertion != Self.nullAssertionID else { return }
            let remaining = self.wakeReleaseDeadline - self.now()
            if remaining > 0.01 {
                self.armWakeReleaseTimer(delay: remaining)
            } else {
                _ = self.releaseAssertionOp(self.userActivityAssertion)
                self.userActivityAssertion = Self.nullAssertionID
            }
        }
    }

    private func cancelWakeRelease() {
        wakeReleaseToken &+= 1
        cancelWakeReleaseTimer?()
        cancelWakeReleaseTimer = nil
    }
}
