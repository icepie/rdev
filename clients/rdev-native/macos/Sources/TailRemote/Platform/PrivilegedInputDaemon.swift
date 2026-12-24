import AppKit
import Darwin
import Foundation
import Security
import ServiceManagement
import SystemConfiguration

/// Manages the embedded SMAppService LaunchDaemon used to inject HID events on the macOS Lock Screen.
@MainActor
enum PrivilegedDaemonService {
    static let plistName = "com.reddawn.tailremote.daemon.plist"
    nonisolated static let socketDirectory = "/var/run/tailremote"
    nonisolated static let socketPath = "/var/run/tailremote/input.sock"

    static var service: SMAppService {
        SMAppService.daemon(plistName: plistName)
    }

    static func setEnabled(_ enabled: Bool) throws {
        if enabled {
            try service.register()
        } else {
            try service.unregister()
        }
    }
}

/// Client that forwards binary input frames to the root LaunchDaemon.
final class PrivilegedInputClient: @unchecked Sendable {
    static let shared = PrivilegedInputClient()
    private let socketPath: String
    private let lock = NSLock()
    private var fd: Int32 = -1

    init(socketPath: String = PrivilegedDaemonService.socketPath) {
        self.socketPath = socketPath
    }

    private static func encodeNDJSONEnvelope(_ envelope: [String: Any]) -> String? {
        guard JSONSerialization.isValidJSONObject(envelope),
              let encoded = try? JSONSerialization.data(withJSONObject: envelope, options: []),
              !encoded.contains(0x0A),
              !encoded.contains(0x0D),
              let json = String(data: encoded, encoding: .utf8) else {
            return nil
        }
        return json + "\n"
    }

    static func buildForwardLine(
        sessionID: String,
        display: CGDirectDisplayID,
        data: Data
    ) -> String? {
        guard BinaryInputFrame.decode(data) != nil else { return nil }
        return encodeNDJSONEnvelope([
            "session": sessionID,
            "display": display,
            "payloadB64": data.base64EncodedString(),
        ])
    }

    func forward(sessionID: String, display: CGDirectDisplayID, data: Data) -> Bool {
        guard let line = Self.buildForwardLine(sessionID: sessionID, display: display, data: data) else {
            return false
        }
        return sendLine(line)
    }

    func release(sessionID: String) {
        guard let line = Self.encodeNDJSONEnvelope(["session": sessionID, "action": "release"]) else { return }
        _ = sendLine(line, connectIfNeeded: false)
    }

    private func sendBytesLocked(_ line: String) -> Bool {
        guard fd >= 0, let bytes = line.data(using: .utf8) else { return false }
        return bytes.withUnsafeBytes { raw -> Bool in
            guard let base = raw.baseAddress else { return false }
            var offset = 0
            while offset < bytes.count {
                let sent = Darwin.send(fd, base.advanced(by: offset), bytes.count - offset, MSG_NOSIGNAL_COMPAT)
                if sent > 0 {
                    offset += sent
                } else if sent < 0 && errno == EINTR {
                    continue
                } else {
                    return false
                }
            }
            return true
        }
    }

    private func sendLine(_ line: String, connectIfNeeded: Bool = true) -> Bool {
        return lock.withLock {
            if fd < 0 {
                guard connectIfNeeded, connectLocked() else { return false }
            }
            if sendBytesLocked(line) { return true }
            closeConnectionLocked()
            guard connectIfNeeded, connectLocked() else { return false }
            guard sendBytesLocked(line) else {
                closeConnectionLocked()
                return false
            }
            return true
        }
    }

    private var MSG_NOSIGNAL_COMPAT: Int32 { 0 }

    private func connectLocked() -> Bool {
        let sock = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        guard sock >= 0 else { return false }
        var nosigpipe: Int32 = 1
        setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let path = socketPath
        let maxLen = MemoryLayout.size(ofValue: addr.sun_path)
        guard path.utf8.count < maxLen else {
            Darwin.close(sock)
            return false
        }
        _ = withUnsafeMutablePointer(to: &addr.sun_path.0) { ptr in
            path.withCString { cstr in
                strncpy(ptr, cstr, maxLen - 1)
            }
        }
        let result = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(sock, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        if result != 0 {
            Darwin.close(sock)
            return false
        }
        fd = sock
        return true
    }

    private func closeConnectionLocked() {
        if fd >= 0 {
            Darwin.close(fd)
            fd = -1
        }
    }
}

/// Headless root daemon entry point (`TailRemote --daemon`), registered via SMAppService.daemon.
enum PrivilegedInputDaemon {
    struct BinaryIdentity: Equatable, Sendable {
        let device: dev_t
        let inode: ino_t
        let bundleVersion: String?

        static func capture(atPath path: String) -> BinaryIdentity? {
            guard !path.isEmpty else { return nil }
            var st = stat()
            guard stat(path, &st) == 0 else { return nil }
            return BinaryIdentity(
                device: st.st_dev,
                inode: st.st_ino,
                bundleVersion: readBundleVersion(forExecutablePath: path)
            )
        }

        private static func readBundleVersion(forExecutablePath path: String) -> String? {
            let plistURL = URL(fileURLWithPath: path)
                .deletingLastPathComponent()
                .deletingLastPathComponent()
                .appendingPathComponent("Info.plist")
            guard let data = try? Data(contentsOf: plistURL),
                  let plist = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any] else {
                return nil
            }
            return plist["CFBundleShortVersionString"] as? String
        }
    }

    static func verifyOnDiskCodeSignature(
        atPath path: String,
        requirement: SecRequirement? = trustedPeerRequirement
    ) -> Bool {
        guard let requirement else { return false }
        var staticCode: SecStaticCode?
        let url = URL(fileURLWithPath: path) as CFURL
        guard SecStaticCodeCreateWithPath(url, [], &staticCode) == errSecSuccess,
              let staticCode else {
            return false
        }
        return SecStaticCodeCheckValidity(staticCode, [], requirement) == errSecSuccess
    }

    static func isBinaryReplaced(
        startup: BinaryIdentity,
        executablePath: String,
        verifySignature: (String) -> Bool = { verifyOnDiskCodeSignature(atPath: $0) }
    ) -> Bool {
        guard let current = BinaryIdentity.capture(atPath: executablePath) else {
            return false
        }
        guard current != startup else {
            return false
        }
        return verifySignature(executablePath)
    }

    private final class RefreshGate: @unchecked Sendable {
        private let lock = NSLock()
        private var triggered = false

        func tryTrigger() -> Bool {
            lock.withLock {
                if triggered { return false }
                triggered = true
                return true
            }
        }
    }

    final class ActiveClientRegistry: @unchecked Sendable {
        private let lock = NSLock()
        private var clients: [Int32: uid_t] = [:]
        private var stopped = false

        func register(fd: Int32, peerUID: uid_t) {
            lock.withLock {
                if stopped {
                    _ = Darwin.shutdown(fd, SHUT_RDWR)
                    return
                }
                clients[fd] = peerUID
            }
        }

        func unregister(fd: Int32) {
            lock.withLock {
                _ = clients.removeValue(forKey: fd)
            }
        }

        @discardableResult
        func revokeUnauthorized(isAuthorized: (uid_t) -> Bool) -> [Int32] {
            lock.withLock {
                var revoked: [Int32] = []
                for (fd, uid) in clients where !isAuthorized(uid) {
                    _ = Darwin.shutdown(fd, SHUT_RDWR)
                    revoked.append(fd)
                }
                for fd in revoked {
                    clients.removeValue(forKey: fd)
                }
                return revoked
            }
        }

        @discardableResult
        func stopAndRevokeAll() -> [Int32] {
            lock.withLock {
                stopped = true
                let revoked = Array(clients.keys)
                for fd in revoked {
                    _ = Darwin.shutdown(fd, SHUT_RDWR)
                }
                clients.removeAll()
                return revoked
            }
        }
    }

    static func performRefreshShutdown(
        serverFD: Int32,
        incomingFD: Int32,
        socketPath: String?,
        registry: ActiveClientRegistry,
        clientGroup: DispatchGroup,
        flushMainQueue: () -> Void = { DispatchQueue.main.sync {} },
        onExit: () -> Void
    ) {
        if incomingFD >= 0 {
            Darwin.close(incomingFD)
        }
        if serverFD >= 0 {
            Darwin.close(serverFD)
        }
        if let socketPath, !socketPath.isEmpty {
            unlink(socketPath)
        }
        _ = registry.stopAndRevokeAll()
        clientGroup.wait()
        flushMainQueue()
        onExit()
    }

    private static func startConsoleUserMonitor(
        registry: ActiveClientRegistry,
        queue: DispatchQueue
    ) -> SCDynamicStore? {
        var context = SCDynamicStoreContext(
            version: 0,
            info: Unmanaged.passUnretained(registry).toOpaque(),
            retain: { ptr in
                UnsafeRawPointer(Unmanaged<ActiveClientRegistry>.fromOpaque(ptr).retain().toOpaque())
            },
            release: { ptr in
                Unmanaged<ActiveClientRegistry>.fromOpaque(ptr).release()
            },
            copyDescription: nil
        )
        guard let store = SCDynamicStoreCreate(
            nil,
            "com.reddawn.tailremote.daemon.console-monitor" as CFString,
            { store, _, info in
                guard let info else { return }
                let registry = Unmanaged<ActiveClientRegistry>.fromOpaque(info).takeUnretainedValue()
                registry.revokeUnauthorized { uid in
                    PrivilegedInputDaemon.isPeerCurrentlyAuthorized(uid, store: store)
                }
            },
            &context
        ) else {
            return nil
        }
        let keys = ["State:/Users/ConsoleUser" as CFString] as CFArray
        guard SCDynamicStoreSetNotificationKeys(store, keys, nil),
              SCDynamicStoreSetDispatchQueue(store, queue) else {
            return nil
        }
        return store
    }

    static func run() -> Never {
        signal(SIGPIPE, SIG_IGN)
        let executablePath = Bundle.main.executablePath ?? CommandLine.arguments.first ?? ""
        let startupIdentity = BinaryIdentity.capture(atPath: executablePath)
        _ = trustedPeerRequirement
        let dir = PrivilegedDaemonService.socketDirectory
        mkdir(dir, 0o755)
        chmod(dir, 0o755)
        let path = PrivilegedDaemonService.socketPath
        unlink(path)

        let serverFD = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        guard serverFD >= 0 else {
            NSLog("TailRemote daemon: socket() failed (%d)", errno)
            exit(1)
        }

        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let maxLen = MemoryLayout.size(ofValue: addr.sun_path)
        _ = withUnsafeMutablePointer(to: &addr.sun_path.0) { ptr in
            path.withCString { cstr in
                strncpy(ptr, cstr, maxLen - 1)
            }
        }
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(serverFD, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        guard bound == 0, Darwin.listen(serverFD, 4) == 0 else {
            NSLog("TailRemote daemon: bind/listen failed (%d)", errno)
            Darwin.close(serverFD)
            exit(1)
        }
        chmod(path, 0o666)
        NSLog("TailRemote daemon: listening on %@", path)

        let acceptQueue = DispatchQueue(label: "com.reddawn.tailremote.daemon.accept", qos: .userInteractive)
        let monitorQueue = DispatchQueue(label: "com.reddawn.tailremote.daemon.console-monitor", qos: .userInteractive)
        let clientQueue = DispatchQueue(label: "com.reddawn.tailremote.daemon.client", qos: .userInteractive, attributes: .concurrent)
        let clientRegistry = ActiveClientRegistry()
        let clientGroup = DispatchGroup()
        let consoleMonitor = startConsoleUserMonitor(registry: clientRegistry, queue: monitorQueue)

        let refreshGate = RefreshGate()
        let refreshIfBinaryReplaced: @Sendable (Int32) -> Bool = { incomingFD in
            guard let startupIdentity else { return false }
            guard isBinaryReplaced(startup: startupIdentity, executablePath: executablePath) else {
                return false
            }
            let shouldExit = refreshGate.tryTrigger()
            if shouldExit {
                NSLog("TailRemote daemon: executable replaced on disk, exiting for respawn")
                performRefreshShutdown(
                    serverFD: serverFD,
                    incomingFD: incomingFD,
                    socketPath: path,
                    registry: clientRegistry,
                    clientGroup: clientGroup,
                    onExit: { exit(0) }
                )
            } else if incomingFD >= 0 {
                Darwin.close(incomingFD)
            }
            return true
        }

        let refreshTimer = DispatchSource.makeTimerSource(queue: monitorQueue)
        refreshTimer.schedule(deadline: .now() + .seconds(5), repeating: .seconds(5), leeway: .seconds(1))
        refreshTimer.setEventHandler {
            _ = refreshIfBinaryReplaced(-1)
        }
        refreshTimer.resume()

        acceptQueue.async {
            while true {
                let clientFD = Darwin.accept(serverFD, nil, nil)
                if clientFD < 0 {
                    if errno == EBADF || errno == EINVAL { return }
                    continue
                }
                if refreshIfBinaryReplaced(clientFD) {
                    return
                }
                guard let peerUID = authenticatedTailRemotePeerUID(clientFD) else {
                    Darwin.close(clientFD)
                    continue
                }
                clientGroup.enter()
                clientQueue.async {
                    defer { clientGroup.leave() }
                    handleClient(clientFD, peerUID: peerUID, registry: clientRegistry)
                }
            }
        }
        withExtendedLifetime((consoleMonitor, refreshTimer)) {
            RunLoop.main.run()
        }
        exit(0)
    }

    private static let trustedPeerRequirement: SecRequirement? = {
        var selfCode: SecCode?
        guard SecCodeCopySelf([], &selfCode) == errSecSuccess, let selfCode else { return nil }
        var staticCode: SecStaticCode?
        guard SecCodeCopyStaticCode(selfCode, [], &staticCode) == errSecSuccess, let staticCode else { return nil }
        var requirement: SecRequirement?
        guard SecCodeCopyDesignatedRequirement(staticCode, [], &requirement) == errSecSuccess else { return nil }
        return requirement
    }()

    static func isAuthorizedPeerUID(_ peerUID: uid_t, consoleUID: uid_t, hasConsoleUser: Bool) -> Bool {
        if peerUID == 0 {
            return true
        }
        guard hasConsoleUser else {
            return false
        }
        return peerUID == consoleUID
    }

    private static func isPeerCurrentlyAuthorized(_ peerUID: uid_t, store: SCDynamicStore? = nil) -> Bool {
        if peerUID == 0 {
            return true
        }
        var consoleUID: uid_t = 0
        let consoleUser = SCDynamicStoreCopyConsoleUser(store, &consoleUID, nil) as String?
        let hasConsoleUser = consoleUser.map { !$0.isEmpty && $0 != "loginwindow" } ?? false
        return isAuthorizedPeerUID(peerUID, consoleUID: consoleUID, hasConsoleUser: hasConsoleUser)
    }

    /// Ensures only a validly signed TailRemote process for root or the active console user can submit HID events.
    private static func authenticatedTailRemotePeerUID(_ fd: Int32) -> uid_t? {
        guard let requirement = trustedPeerRequirement else { return nil }
        var token = audit_token_t()
        var len = socklen_t(MemoryLayout<audit_token_t>.size)
        guard getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &token, &len) == 0,
              len == socklen_t(MemoryLayout<audit_token_t>.size) else { return nil }
        var peerUID: uid_t = 0
        var peerGID: gid_t = 0
        guard getpeereid(fd, &peerUID, &peerGID) == 0,
              peerUID == uid_t(token.val.1) else { return nil }
        guard isPeerCurrentlyAuthorized(peerUID) else {
            return nil
        }
        let tokenData = withUnsafeBytes(of: &token) { Data($0) }
        var peerCode: SecCode?
        let attrs = [kSecGuestAttributeAudit: tokenData] as CFDictionary
        guard SecCodeCopyGuestWithAttributes(nil, attrs, [], &peerCode) == errSecSuccess,
              let peerCode else { return nil }
        guard SecCodeCheckValidity(peerCode, [], requirement) == errSecSuccess else { return nil }
        return peerUID
    }

    private static func handleClient(_ fd: Int32, peerUID: uid_t, registry: ActiveClientRegistry) {
        let store = peerUID == 0
            ? nil
            : SCDynamicStoreCreate(nil, "com.reddawn.tailremote.daemon" as CFString, nil, nil)
        var sessions: [String: PlatformInputSession] = [:]
        processClientStream(
            fd: fd,
            peerUID: peerUID,
            registry: registry,
            isAuthorized: { uid in
                isPeerCurrentlyAuthorized(uid, store: store)
            },
            onRelease: { sessionKey in
                DispatchQueue.main.sync {
                    if let session = sessions.removeValue(forKey: sessionKey) {
                        session.releaseHeld()
                    }
                }
            },
            onDispatch: { sessionKey, displayID, payloadData in
                DispatchQueue.main.sync {
                    PlatformPower.wakeDisplay(minInterval: 1.0)
                    let session = sessions[sessionKey] ?? {
                        let created = PlatformInputSession(display: displayID)
                        sessions[sessionKey] = created
                        return created
                    }()
                    session.handleDirect(payloadData)
                }
            },
            onReleaseAll: {
                DispatchQueue.main.sync {
                    for session in sessions.values { session.releaseHeld() }
                    sessions.removeAll()
                }
            }
        )
    }

    static func processClientStream(
        fd: Int32,
        peerUID: uid_t,
        registry: ActiveClientRegistry? = nil,
        isAuthorized: (uid_t) -> Bool,
        onRelease: (String) -> Void,
        onDispatch: (String, CGDirectDisplayID, Data) -> Void,
        onReleaseAll: () -> Void
    ) {
        registry?.register(fd: fd, peerUID: peerUID)
        defer {
            registry?.unregister(fd: fd)
            Darwin.close(fd)
        }
        var buffer = Data()
        let maxBufferBytes = 128 * 1024
        var chunk = [UInt8](repeating: 0, count: 4096)
        var active = isAuthorized(peerUID)

        while active {
            let n = Darwin.read(fd, &chunk, chunk.count)
            if n <= 0 { break }
            if buffer.count + n > maxBufferBytes {
                NSLog("TailRemote daemon: client exceeded max line buffer (%d bytes)", maxBufferBytes)
                break
            }
            buffer.append(chunk, count: n)
            while let newline = buffer.firstIndex(of: 0x0A) {
                let line = buffer.prefix(upTo: newline)
                buffer.removeSubrange(...newline)
                guard isAuthorized(peerUID) else {
                    active = false
                    break
                }
                guard !line.isEmpty,
                      let obj = try? JSONSerialization.jsonObject(with: line) as? [String: Any] else {
                    continue
                }
                if (obj["action"] as? String) == "release",
                   let sessionKey = obj["session"] as? String, !sessionKey.isEmpty {
                    onRelease(sessionKey)
                    continue
                }
                guard let rawDisplay = obj["display"] as? NSNumber,
                      let b64 = obj["payloadB64"] as? String,
                      let payloadData = Data(base64Encoded: b64),
                      BinaryInputFrame.decode(payloadData) != nil else {
                    continue
                }
                let displayID = CGDirectDisplayID(rawDisplay.uint32Value)
                let sessionKey = (obj["session"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? "display-\(displayID)"
                onDispatch(sessionKey, displayID, payloadData)
            }
        }
        onReleaseAll()
    }
}
