import Darwin
import Foundation
import os
import Security

/// TailRemote receives HTTPS signaling through a private Tailscale Serve route.
/// The media socket is negotiated separately using the host's tailnet address.
struct TSAccess: Sendable {
    static let localPort: UInt16 = 17581
    static let localAuthority = "127.0.0.1:\(localPort)"
    static let localURL = URL(string: "http://\(localAuthority)")!
    static let remotePort = 7443

    let url: URL
    let addresses: [String]
    let peers: [Node]
    let online: Bool

    init(url: URL, addresses: [String], peers: [Node], online: Bool = true) {
        self.url = url
        self.addresses = addresses
        self.peers = peers
        self.online = online
    }

    struct AccessError: LocalizedError, Equatable {
        let errorDescription: String?
        let isTransient: Bool
        let preservesRemoteOrigin: Bool

        init(_ message: String, isTransient: Bool = false, preservesRemoteOrigin: Bool = false) {
            self.errorDescription = message
            self.isTransient = isTransient
            self.preservesRemoteOrigin = preservesRemoteOrigin
        }

        static let reconnecting = AccessError("Tailscale is reconnecting...", isTransient: true, preservesRemoteOrigin: true)
        static let reconnectingUnconfigured = AccessError("Tailscale is reconnecting...", isTransient: true, preservesRemoteOrigin: false)
        static let tunRequired = AccessError(
            "Tailscale userspace networking (TUN=false) is not supported. Enable Tailscale TUN mode (or use Tailscale.app), or use Direct Network."
        )
    }

    struct ValidatedStatus: Sendable {
        let url: URL
        let host: String
        let addresses: [String]
        let certDomains: [String]
        let peers: [Node]
        let online: Bool
    }

    static let reconnectGraceDelay: Duration = .seconds(2)

    static func isTransientError(_ error: Error) -> Bool {
        (error as? AccessError)?.isTransient == true
    }

    static func preservesRemoteOriginOnError(_ error: Error) -> Bool {
        (error as? AccessError)?.preservesRemoteOrigin == true
    }

    static func connect() async throws -> TSAccess {
        try await Task.detached(priority: .utility) { try configure() }.value
    }

    /// Connects to Tailscale with a single-retry grace window for transient failures
    /// (such as brief sleep-wake `Online == false` or CLI timeouts) when already connected.
    static func connectWithGrace(
        wasConnected: Bool,
        graceDelay: Duration = reconnectGraceDelay,
        connect: () async throws -> TSAccess = { try await TSAccess.connect() },
        sleep: (Duration) async throws -> Void = { try await Task.sleep(for: $0) }
    ) async throws -> TSAccess {
        let access: TSAccess
        do {
            access = try await connect()
        } catch {
            guard wasConnected, isTransientError(error) else {
                throw error
            }
            try await sleep(graceDelay)
            do {
                return try await connect()
            } catch let retryError {
                if !preservesRemoteOriginOnError(error),
                   let accessError = retryError as? AccessError,
                   accessError.preservesRemoteOrigin {
                    throw AccessError(
                        accessError.errorDescription ?? "Tailscale is reconnecting...",
                        isTransient: accessError.isTransient,
                        preservesRemoteOrigin: false
                    )
                }
                throw retryError
            }
        }
        guard wasConnected, !access.online else {
            return access
        }
        try await sleep(graceDelay)
        return try await connect()
    }

    struct Node: Sendable {
        let ID: String
        let HostName: String?
        let DNSName: String
        let OS: String
        let Online: Bool
        let Active: Bool?
        let TailscaleIPs: [String]?
        let CurAddr: String?
        let Relay: String?
        let LastSeen: String?

        init?(dictionary dict: [String: Any]) {
            guard let id = dict["ID"] as? String,
                  let dns = dict["DNSName"] as? String,
                  let os = dict["OS"] as? String,
                  let online = JSONObject.bool(dict, "Online") else { return nil }
            self.ID = id
            self.HostName = dict["HostName"] as? String
            self.DNSName = dns
            self.OS = os
            self.Online = online
            self.Active = JSONObject.bool(dict, "Active")
            self.TailscaleIPs = dict["TailscaleIPs"] as? [String]
            self.CurAddr = dict["CurAddr"] as? String
            self.Relay = dict["Relay"] as? String
            self.LastSeen = dict["LastSeen"] as? String
        }

        var url: URL? {
            let host = DNSName.trimmingCharacters(in: CharacterSet(charactersIn: "."))
            return host.isEmpty ? nil : URL(string: "https://\(host):\(TSAccess.remotePort)")
        }

        var networkPath: String? {
            if let cur = CurAddr?.trimmingCharacters(in: .whitespacesAndNewlines), !cur.isEmpty {
                return "direct"
            }
            if let relay = Relay?.trimmingCharacters(in: .whitespacesAndNewlines), !relay.isEmpty {
                return "relay:\(relay)"
            }
            return nil
        }

        /// Path reported for peer list display.
        var activeNetworkPath: String? {
            if let cur = CurAddr?.trimmingCharacters(in: .whitespacesAndNewlines), !cur.isEmpty {
                return "direct"
            }
            if Active == true, let relay = Relay?.trimmingCharacters(in: .whitespacesAndNewlines), !relay.isEmpty {
                return "relay:\(relay)"
            }
            return nil
        }
    }

    private struct State {
        let BackendState: String
        let TUN: Bool?
        let `Self`: Node?
        let Peer: [String: Node]?
        let CertDomains: [String]?

        init(data: Data) throws {
            let dict = try JSONObject.decode(data)
            guard let backendState = dict["BackendState"] as? String else {
                throw AccessError("Unexpected Tailscale status output.")
            }
            self.BackendState = backendState
            self.TUN = JSONObject.bool(dict, "TUN")
            self.`Self` = (dict["Self"] as? [String: Any]).flatMap(Node.init(dictionary:))
            if let rawPeers = dict["Peer"] as? [String: Any] {
                var parsed: [String: Node] = [:]
                for (k, v) in rawPeers {
                    if let obj = v as? [String: Any], let node = Node(dictionary: obj) { parsed[k] = node }
                }
                self.Peer = parsed
            } else {
                self.Peer = nil
            }
            self.CertDomains = dict["CertDomains"] as? [String]
        }
    }

    static let defaultCandidatePaths = [
        "/Applications/Tailscale.app/Contents/MacOS/Tailscale",
        "/Applications/Tailscale.localized/Tailscale.app/Contents/MacOS/Tailscale",
        "/opt/homebrew/bin/tailscale",
        "/usr/local/bin/tailscale"
    ]

    private static let executableCache = OSAllocatedUnfairLock<String?>(initialState: nil)
    private static let tailscaleTeamID = "W5364U7YZB"
    private static let adminGroupID: gid_t = 80

    private static func canonicalPath(_ path: String) -> String? {
        guard let cstr = Darwin.realpath(path, nil) else { return nil }
        defer { free(cstr) }
        return String(cString: cstr)
    }

    private static func hasTrustedParentDirectories(for path: String, uid: uid_t) -> Bool {
        let rawDir = URL(fileURLWithPath: path).deletingLastPathComponent().path
        guard var dir = canonicalPath(rawDir) else { return false }
        while !dir.isEmpty {
            var st = stat()
            guard Darwin.lstat(dir, &st) == 0,
                  (st.st_mode & S_IFMT) == S_IFDIR,
                  st.st_uid == 0 || st.st_uid == uid,
                  (st.st_mode & 0o002) == 0 else {
                return false
            }
            if (st.st_mode & 0o020) != 0 && st.st_gid != 0 && st.st_gid != adminGroupID {
                return false
            }
            if dir == "/" { break }
            let parent = URL(fileURLWithPath: dir).deletingLastPathComponent().path
            if parent == dir { break }
            dir = parent
        }
        return true
    }

    private static func hasValidTailscaleAppSignature(at path: String) -> Bool {
        var staticCode: SecStaticCode?
        guard SecStaticCodeCreateWithPath(URL(fileURLWithPath: path) as CFURL, [], &staticCode) == errSecSuccess,
              let code = staticCode else {
            return false
        }
        var requirement: SecRequirement?
        guard SecRequirementCreateWithString("anchor apple generic" as CFString, [], &requirement) == errSecSuccess,
              let req = requirement,
              SecStaticCodeCheckValidity(code, [], req) == errSecSuccess else {
            return false
        }
        var infoRef: CFDictionary?
        guard SecCodeCopySigningInformation(code, SecCSFlags(rawValue: kSecCSSigningInformation), &infoRef) == errSecSuccess,
              let info = infoRef as? [String: Any],
              let teamID = info[kSecCodeInfoTeamIdentifier as String] as? String else {
            return false
        }
        return teamID == tailscaleTeamID
    }

    static func isTrustedExecutable(at path: String) -> Bool {
        guard path.hasPrefix("/") else { return false }
        let uid = geteuid()
        guard hasTrustedParentDirectories(for: path, uid: uid),
              let resolved = canonicalPath(path) else {
            return false
        }
        var st = stat()
        guard Darwin.lstat(resolved, &st) == 0,
              (st.st_mode & S_IFMT) == S_IFREG,
              st.st_uid == 0 || st.st_uid == uid,
              (st.st_mode & 0o111) != 0,
              (st.st_mode & 0o022) == 0 else {
            return false
        }
        guard hasTrustedParentDirectories(for: resolved, uid: uid) else { return false }
        if path.hasPrefix("/Applications/Tailscale.app/") ||
           path.hasPrefix("/Applications/Tailscale.localized/Tailscale.app/") {
            return hasValidTailscaleAppSignature(at: resolved)
        }
        return true
    }

    static func isInstalled(candidates: [String] = defaultCandidatePaths) -> Bool {
        for path in candidates where FileManager.default.isExecutableFile(atPath: path) {
            if isTrustedExecutable(at: path) {
                return true
            }
        }
        return false
    }

    static func resolveExecutable(candidates: [String] = defaultCandidatePaths) throws -> String {
        for path in candidates where FileManager.default.isExecutableFile(atPath: path) {
            guard isTrustedExecutable(at: path) else { continue }
            if (try? run(path, ["--version"])) != nil {
                return path
            }
        }
        throw AccessError("Connect Tailscale to continue.")
    }

    static func cachedExecutable(candidates: [String] = defaultCandidatePaths) throws -> String {
        if let cached = executableCache.withLock({ $0 }),
           candidates.contains(cached),
           FileManager.default.isExecutableFile(atPath: cached),
           isTrustedExecutable(at: cached) {
            return cached
        }
        let resolved = try resolveExecutable(candidates: candidates)
        executableCache.withLock { $0 = resolved }
        return resolved
    }

    static func invalidateCachedExecutable(_ path: String? = nil) {
        executableCache.withLock { cached in
            if path == nil || cached == path {
                cached = nil
            }
        }
    }

    private static func executable() throws -> String {
        try cachedExecutable()
    }

    private static func status(_ cli: String) throws -> State {
        let state = try State(data: run(cli, ["status", "--json"]))
        if state.BackendState == "Starting" {
            throw AccessError.reconnecting
        }
        guard state.BackendState == "Running" else { throw AccessError("Connect to Tailscale.") }
        return state
    }

    struct Link: Sendable {
        let hostIPs: [String]
        let viewer: Node
    }

    func cachedLink(from clientIP: String?) throws -> Link? {
        guard !addresses.isEmpty else { return nil }
        guard let clientIP, !addresses.contains(clientIP) else {
            throw PlatformError("This is your own Mac. Choose another desktop from the TailRemote menu.", status: 409)
        }
        guard let viewer = peers.first(where: { $0.TailscaleIPs?.contains(clientIP) == true }) else {
            return nil
        }
        let hostIPs = addresses.filter { !$0.contains(":") } + addresses.filter { $0.contains(":") }
        return Link(hostIPs: hostIPs, viewer: viewer)
    }

    static func linkSync(from clientIP: String?) throws -> Link {
        let state = try status(executable())
        guard let own = state.Self, let ips = own.TailscaleIPs, !ips.isEmpty else {
            throw AccessError("Tailscale address unavailable.")
        }
        guard let clientIP, own.TailscaleIPs?.contains(clientIP) != true else {
            throw PlatformError("This is your own Mac. Choose another desktop from the TailRemote menu.", status: 409)
        }
        guard let viewer = state.Peer?.values.first(where: { $0.TailscaleIPs?.contains(clientIP) == true }) else {
            throw AccessError("Could not identify the viewing device on Tailscale.")
        }
        let hostIPs = ips.filter { !$0.contains(":") } + ips.filter { $0.contains(":") }
        return Link(hostIPs: hostIPs, viewer: viewer)
    }

    static func link(from clientIP: String?, completion: @escaping @Sendable (Result<Link, Error>) -> Void) {
        DispatchQueue.global(qos: .userInitiated).async {
            completion(Result { try linkSync(from: clientIP) })
        }
    }

    private final class PathCache: @unchecked Sendable {
        private let lock = NSLock()
        private var fetchedAt: Date = .distantPast
        private var refreshing = false
        private var paths: [String: String] = [:]

        func path(for viewerID: String, fallback: String?) -> String? {
            let now = Date()
            let (cached, shouldRefresh) = lock.withLock { () -> (String?, Bool) in
                let hit = paths[viewerID]
                if !refreshing && now.timeIntervalSince(fetchedAt) >= 5 {
                    refreshing = true
                    return (hit, true)
                }
                return (hit, false)
            }
            if shouldRefresh {
                DispatchQueue.global(qos: .utility).async {
                    let nodes = try? TSAccess.peersSync()
                    self.lock.withLock {
                        if let nodes {
                            var next: [String: String] = [:]
                            for node in nodes {
                                if let path = node.networkPath { next[node.ID] = path }
                            }
                            self.paths = next
                        }
                        self.fetchedAt = Date()
                        self.refreshing = false
                    }
                }
            }
            return cached ?? fallback
        }
    }

    private static let pathCache = PathCache()

    static func connectionPath(for viewerID: String, fallback: String? = nil) -> String? {
        pathCache.path(for: viewerID, fallback: fallback)
    }

    static func peersSync() throws -> [Node] {
        let state = try status(executable())
        return Array((state.Peer ?? [:]).values)
    }

    static func peers(completion: @escaping @Sendable (Result<[Node], Error>) -> Void) {
        DispatchQueue.global(qos: .utility).async {
            completion(Result { try peersSync() })
        }
    }

    static func validateStatus(data: Data, allowOfflineSelf: Bool = false) throws -> ValidatedStatus {
        let state = try State(data: data)
        if state.BackendState == "Starting" {
            throw AccessError.reconnecting
        }
        guard state.BackendState == "Running" else {
            throw AccessError("Connect to Tailscale.")
        }
        guard state.TUN != false else {
            throw AccessError.tunRequired
        }
        guard let node = state.Self, let addresses = node.TailscaleIPs,
              !addresses.isEmpty, let url = node.url, let host = url.host else {
            throw AccessError("A Tailscale address and DNS name are required for HTTPS.")
        }
        guard node.Online || allowOfflineSelf else {
            throw AccessError.reconnecting
        }
        let certDomains = state.CertDomains ?? []
        if node.Online && certDomains.isEmpty {
            throw AccessError("Enable MagicDNS and HTTPS Certificates in your Tailscale Admin Console (https://login.tailscale.com/admin/dns).")
        }
        return ValidatedStatus(
            url: url,
            host: host,
            addresses: addresses,
            certDomains: certDomains,
            peers: Array((state.Peer ?? [:]).values),
            online: node.Online
        )
    }

    enum ServeRouteState: Equatable {
        case alreadyConfigured
        case needsConfigure
    }

    private static func isOwnServeWebEntry(_ value: Any, localPort: UInt16) -> Bool {
        guard let webEntry = value as? [String: Any],
              let handlers = webEntry["Handlers"] as? [String: Any],
              handlers.count == 1,
              let rootHandler = handlers["/"] as? [String: Any],
              rootHandler["Path"] == nil,
              rootHandler["Text"] == nil,
              let proxy = rootHandler["Proxy"] as? String else {
            return false
        }
        return proxy == "http://127.0.0.1:\(localPort)" || proxy == "http://localhost:\(localPort)"
    }

    static func evaluateServeConfig(
        _ config: [String: Any],
        authority: String,
        remotePort: Int = remotePort,
        localPort: UInt16 = localPort
    ) throws -> ServeRouteState {
        let portKey = String(remotePort)
        let portSuffix = ":\(remotePort)"
        if let allowFunnel = config["AllowFunnel"] as? [String: Any] {
            for key in allowFunnel.keys where key.hasSuffix(portSuffix) {
                if JSONObject.bool(allowFunnel, key) == true {
                    throw AccessError("Tailscale port \(remotePort) is public. TailRemote requires a private Serve route.")
                }
            }
        }
        let tcpMap = config["TCP"] as? [String: Any]
        let rawTCP = tcpMap?[portKey]
        let tcpExists = rawTCP != nil
        let tcpIsHTTPS = (rawTCP as? [String: Any]).flatMap { JSONObject.bool($0, "HTTPS") } == true

        if tcpExists && !tcpIsHTTPS {
            throw AccessError("Tailscale port \(remotePort) already serves a different application.")
        }

        let webMap = config["Web"] as? [String: Any] ?? [:]
        var portWebCount = 0
        var hasCurrentAuthority = false
        var allPortWebEntriesAreOurs = true

        for (key, value) in webMap where key.hasSuffix(portSuffix) {
            portWebCount += 1
            if key == authority {
                hasCurrentAuthority = true
            }
            if !isOwnServeWebEntry(value, localPort: localPort) {
                allPortWebEntriesAreOurs = false
            }
        }

        if portWebCount == 0 {
            if tcpExists {
                throw AccessError("Tailscale port \(remotePort) already serves a different application.")
            }
            return .needsConfigure
        }

        guard allPortWebEntriesAreOurs else {
            throw AccessError("Tailscale port \(remotePort) already serves a different application.")
        }

        if tcpIsHTTPS && hasCurrentAuthority {
            return .alreadyConfigured
        }
        return .needsConfigure
    }

    private static func configure() throws -> TSAccess {
        try configure(cli: executable())
    }

    static func configure(cli: String) throws -> TSAccess {
        let validated = try validateStatus(data: run(cli, ["status", "--json"]), allowOfflineSelf: true)
        let authority = "\(validated.host):\(remotePort)"
        let config = try JSONObject.decode(run(cli, ["serve", "status", "--json"]))
        if try evaluateServeConfig(config, authority: authority) == .needsConfigure {
            guard validated.online else {
                throw AccessError.reconnectingUnconfigured
            }
            _ = try run(
                cli,
                ["serve", "--bg", "--https=\(remotePort)", localURL.absoluteString],
                preservesRemoteOriginOnFailure: false
            )
        }
        return TSAccess(url: validated.url, addresses: validated.addresses, peers: validated.peers, online: validated.online)
    }

    private static func run(
        _ executable: String,
        _ arguments: [String],
        preservesRemoteOriginOnFailure: Bool = true
    ) throws -> Data {
        let task = Process()
        task.executableURL = URL(fileURLWithPath: executable)
        task.arguments = arguments
        // Tailscale.app uses TERM to select its CLI when invoked by a GUI app.
        var environment = ProcessInfo.processInfo.environment
        environment["TERM"] = "dumb"
        task.environment = environment
        task.standardInput = FileHandle.nullDevice
        let pipe = Pipe()
        task.standardOutput = pipe
        // Status is JSON; Tailscale can write version warnings to stderr.
        let errors = Pipe()
        task.standardError = errors
        do {
            try task.run()
        } catch {
            invalidateCachedExecutable(executable)
            throw error
        }
        // Drain stdout and stderr concurrently.
        let errBox = LockedData()
        let errDone = DispatchSemaphore(value: 0)
        DispatchQueue.global(qos: .userInitiated).async {
            errBox.set(errors.fileHandleForReading.readDataToEndOfFile())
            errDone.signal()
        }
        let output = pipe.fileHandleForReading.readDataToEndOfFile()
        errDone.wait()
        let detail = errBox.get()
        task.waitUntilExit()
        guard task.terminationStatus == 0 else {
            invalidateCachedExecutable(executable)
            let message = String(decoding: detail + output, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            throw AccessError(
                message.isEmpty ? "Tailscale exited with code \(task.terminationStatus)." : message,
                isTransient: true,
                preservesRemoteOrigin: preservesRemoteOriginOnFailure
            )
        }
        return output
    }
}

private final class LockedData: @unchecked Sendable {
    private let lock = NSLock()
    private var data = Data()
    func set(_ value: Data) { lock.withLock { data = value } }
    func get() -> Data { lock.withLock { data } }
}

/// Manages bounded Tailscale reconnection retries after disconnects, wake, or network changes.
@MainActor
final class TailnetRecoveryController {
    nonisolated static let defaultWakeDelay: Duration = .seconds(2)
    nonisolated static let defaultNetworkDebounceDelay: Duration = .seconds(1)
    nonisolated static let defaultFastRetryInterval: Duration = .seconds(5)
    nonisolated static let defaultFastRetryCount = 6
    nonisolated static let defaultSlowRetryInterval: Duration = .seconds(30)

    private let wakeDelay: Duration
    private let networkDebounceDelay: Duration
    private let fastRetryInterval: Duration
    private let fastRetryCount: Int
    private let slowRetryInterval: Duration
    private let sync: @MainActor () async -> Bool
    private let sleep: @MainActor (Duration) async throws -> Void

    private var recoveryTask: Task<Void, Never>?
    private var activeSyncTask: Task<Bool, Never>?
    private var activeSyncGeneration: UInt64 = 0
    private var generation: UInt64 = 0
    private var stopped = false

    init(
        wakeDelay: Duration = defaultWakeDelay,
        networkDebounceDelay: Duration = defaultNetworkDebounceDelay,
        fastRetryInterval: Duration = defaultFastRetryInterval,
        fastRetryCount: Int = defaultFastRetryCount,
        slowRetryInterval: Duration = defaultSlowRetryInterval,
        sync: @escaping @MainActor () async -> Bool,
        sleep: @escaping @MainActor (Duration) async throws -> Void = { try await Task.sleep(for: $0) }
    ) {
        self.wakeDelay = wakeDelay
        self.networkDebounceDelay = networkDebounceDelay
        self.fastRetryInterval = fastRetryInterval
        self.fastRetryCount = max(0, fastRetryCount)
        self.slowRetryInterval = slowRetryInterval
        self.sync = sync
        self.sleep = sleep
    }

    var isRecovering: Bool { recoveryTask != nil }
    var currentGeneration: UInt64 { generation }

    @discardableResult
    func performSync(requireFreshGeneration: Bool = false) async -> Bool {
        while let existing = activeSyncTask {
            let existingGen = activeSyncGeneration
            let result = await existing.value
            if !requireFreshGeneration || existingGen == generation {
                return result
            }
            if Task.isCancelled || stopped {
                return false
            }
        }
        guard !stopped, !Task.isCancelled else { return false }

        let syncGen = generation
        let task = Task { @MainActor [weak self] () -> Bool in
            guard let self else { return false }
            defer {
                if self.activeSyncTask != nil && self.activeSyncGeneration == syncGen {
                    self.activeSyncTask = nil
                }
            }
            let connected = await self.sync()
            guard !Task.isCancelled, !self.stopped else { return connected }
            self.updateConnectionState(connected: connected, generation: syncGen)
            return connected
        }
        activeSyncGeneration = syncGen
        activeSyncTask = task
        return await task.value
    }

    func updateConnectionState(connected: Bool, generation expectedGeneration: UInt64? = nil) {
        guard !stopped else { return }
        if connected {
            if expectedGeneration == nil || expectedGeneration == generation {
                cancelRecovery()
            }
        } else if recoveryTask == nil {
            startLoop(initialDelay: nil, syncImmediately: false)
        }
    }

    func handleWake() {
        guard !stopped else { return }
        startLoop(initialDelay: wakeDelay, syncImmediately: true)
    }

    func handleNetworkSatisfied(isConnected: Bool) {
        guard !stopped, !isConnected else { return }
        startLoop(initialDelay: networkDebounceDelay, syncImmediately: true)
    }

    func stop() {
        stopped = true
        activeSyncTask?.cancel()
        activeSyncTask = nil
        cancelRecovery()
    }

    private func cancelRecovery() {
        generation &+= 1
        recoveryTask?.cancel()
        recoveryTask = nil
    }

    private func startLoop(initialDelay: Duration?, syncImmediately: Bool) {
        generation &+= 1
        let currentGen = generation
        recoveryTask?.cancel()
        recoveryTask = Task { @MainActor [weak self] in
            defer {
                if let self, self.generation == currentGen {
                    self.recoveryTask = nil
                }
            }
            guard let self else { return }
            if let initialDelay {
                do { try await self.sleep(initialDelay) }
                catch { return }
            }
            guard !Task.isCancelled, !self.stopped else { return }

            if syncImmediately {
                if await self.performSync(requireFreshGeneration: true) { return }
                guard !Task.isCancelled, !self.stopped else { return }
            }

            var fastAttempts = 0
            while !Task.isCancelled && !self.stopped {
                let delay = fastAttempts < self.fastRetryCount ? self.fastRetryInterval : self.slowRetryInterval
                if fastAttempts < self.fastRetryCount {
                    fastAttempts += 1
                }
                do { try await self.sleep(delay) }
                catch { return }
                guard !Task.isCancelled, !self.stopped else { return }
                if await self.performSync(requireFreshGeneration: true) { return }
            }
        }
    }
}
