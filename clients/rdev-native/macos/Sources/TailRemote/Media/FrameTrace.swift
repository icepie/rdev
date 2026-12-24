import CoreMedia
import Foundation

// Enabled by the developer launching the host. These traces contain timestamps
// and counters only. CSV writes are batched on a separate queue.
final class FrameTrace {
    static var nowMs: Double { CMClockGetTime(CMClockGetHostTimeClock()).seconds * 1000 }
#if !TAILREMOTE_RELEASE_APP
    static let directory = ProcessInfo.processInfo.environment["TAILREMOTE_TRACE_DIR"].map {
        URL(fileURLWithPath: $0, isDirectory: true)
    }

    private let writer = DispatchQueue(label: "TailRemote.frameTrace")
    private let handle: FileHandle
    private let lock = NSLock()
    private var pending: String
    private var count = 0

    init?(file: String, columns: String) {
        guard let url = Self.directory?.appendingPathComponent(file),
              FileManager.default.createFile(atPath: url.path, contents: nil),
              let file = try? FileHandle(forWritingTo: url) else { return nil }
        handle = file
        pending = columns + "\n"
    }

    func append(_ line: String) {
        lock.lock()
        pending += line + "\n"
        count += 1
        if count == 64 { enqueue() }
        lock.unlock()
    }

    private func enqueue() {
        let data = pending.data(using: .utf8)!
        writer.async { [handle] in try? handle.write(contentsOf: data) }
        pending = ""
        count = 0
    }

    func flush() {
        lock.lock()
        if !pending.isEmpty { enqueue() }
        lock.unlock()
        writer.sync {}
    }

    deinit {
        if !pending.isEmpty { enqueue() }
        writer.sync { try? handle.close() }
    }
#endif
}
