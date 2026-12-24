import CoreGraphics
import Foundation
import ServiceManagement

final class PlatformStatusCache: @unchecked Sendable {
    struct Snapshot: Sendable {
        let screenRecording: Bool
        let launchAtLogin: Bool
    }

    static let shared = PlatformStatusCache {
        Snapshot(
            screenRecording: CGPreflightScreenCaptureAccess(),
            launchAtLogin: SMAppService.mainApp.status == .enabled
        )
    }

    private let lock = NSLock()
    private let queue = DispatchQueue(label: "com.tailremote.system-status", qos: .utility)
    private let load: @Sendable () -> Snapshot
    private let ttlNs: UInt64
    private var cached: Snapshot?
    private var updatedAt: UInt64 = 0
    private var generation: UInt64 = 0
    private var refreshing = false
    private var waiters: [CheckedContinuation<Snapshot, Never>] = []

    init(ttlNs: UInt64 = 2_000_000_000, load: @escaping @Sendable () -> Snapshot) {
        self.ttlNs = ttlNs
        self.load = load
    }

    func invalidate() {
        lock.lock()
        generation &+= 1
        cached = nil
        let shouldStart = !refreshing
        if shouldStart { refreshing = true }
        lock.unlock()
        if shouldStart { scheduleRefresh() }
    }

    private func readCached() -> Snapshot? {
        let now = DispatchTime.now().uptimeNanoseconds
        let (value, shouldStart): (Snapshot?, Bool) = lock.withLock {
            guard let value = cached else { return (nil, false) }
            let stale = now >= updatedAt && (now - updatedAt) >= ttlNs
            if stale && !value.screenRecording { return (nil, false) }
            let start = stale && !refreshing
            if start { refreshing = true }
            return (value, start)
        }
        if shouldStart { scheduleRefresh() }
        return value
    }

    func snapshot() async -> Snapshot {
        if let value = readCached() { return value }

        return await withCheckedContinuation { continuation in
            let now = DispatchTime.now().uptimeNanoseconds
            let (immediate, shouldStart): (Snapshot?, Bool) = lock.withLock {
                if let value = cached {
                    let stale = now >= updatedAt && (now - updatedAt) >= ttlNs
                    if !stale || value.screenRecording { return (value, false) }
                }
                waiters.append(continuation)
                let start = !refreshing
                if start { refreshing = true }
                return (nil, start)
            }
            if let immediate {
                continuation.resume(returning: immediate)
                return
            }
            if shouldStart { scheduleRefresh() }
        }
    }

    private func scheduleRefresh() {
        queue.async { [weak self] in
            self?.runRefreshLoop()
        }
    }

    private func runRefreshLoop() {
        while true {
            lock.lock()
            let revision = generation
            lock.unlock()

            let value = load()

            lock.lock()
            if revision != generation {
                lock.unlock()
                continue
            }
            cached = value
            updatedAt = DispatchTime.now().uptimeNanoseconds
            refreshing = false
            let pending = waiters
            waiters.removeAll(keepingCapacity: false)
            lock.unlock()

            for waiter in pending {
                waiter.resume(returning: value)
            }
            return
        }
    }
}
