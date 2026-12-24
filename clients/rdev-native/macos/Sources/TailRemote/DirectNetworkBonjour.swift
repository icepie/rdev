import Foundation

final class DirectNetworkAdvertiser: NSObject, NetServiceDelegate, @unchecked Sendable {
    static let serviceType = "_tailremote._tcp."
    static let serviceDomain = "local."

    private struct AdvertisedConfig: Equatable {
        let name: String
        let host: String?
        let port: UInt16
        let scheme: String
        let url: String?
    }

    private let lock = NSLock()
    private var generation: UInt64 = 0
    private var thread: Thread?
    private var runLoop: CFRunLoop?
    private var service: NetService?
    private var published = false
    private var activeConfig: AdvertisedConfig?

    deinit {
        stop()
    }

    static func buildTXTRecord(
        name: String,
        host: String?,
        port: UInt16,
        scheme: String = "http",
        url: String? = nil
    ) -> [String: Data] {
        let trimmedName = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let displayName = trimmedName.isEmpty ? "Mac" : trimmedName
        if let url {
            let trimmedURL = url.trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmedURL.isEmpty {
                return [
                    "name": Data(displayName.utf8),
                    "os": Data("macOS".utf8),
                    "url": Data(trimmedURL.utf8),
                ]
            }
        }
        var txt: [String: Data] = [
            "name": Data(displayName.utf8),
            "os": Data("macOS".utf8),
            "port": Data(String(port).utf8),
            "scheme": Data(scheme.utf8),
        ]
        if let host {
            let trimmedHost = host.trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmedHost.isEmpty {
                txt["host"] = Data(trimmedHost.utf8)
            }
        }
        return txt
    }

    func sync(remoteURL: String?, directPort: UInt16?) {
        if let remoteURL {
            let trimmed = remoteURL.trimmingCharacters(in: .whitespacesAndNewlines)
            if let parsed = URL(string: trimmed),
               parsed.scheme?.lowercased() == "https",
               let host = parsed.host, !host.isEmpty {
                let port = parsed.port.flatMap { UInt16(exactly: $0) } ?? UInt16(TSAccess.remotePort)
                start(port: port, url: trimmed)
                return
            }
        }
        if let directPort, directPort > 0 {
            start(port: directPort)
            return
        }
        stop()
    }

    func start(
        name: String? = nil,
        host: String? = nil,
        port: UInt16,
        scheme: String = "http",
        url: String? = nil
    ) {
        guard port > 0 else {
            stop()
            return
        }

        let resolvedName = (name ?? Host.current().localizedName ?? "Mac")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let displayName = resolvedName.isEmpty ? "Mac" : resolvedName
        let trimmedURL = url?.trimmingCharacters(in: .whitespacesAndNewlines)
        let resolvedURL = (trimmedURL?.isEmpty == false) ? trimmedURL : nil
        let resolvedHost = resolvedURL == nil ? (host ?? DirectNetwork.interfaces().first?.address) : nil
        let nextConfig = AdvertisedConfig(
            name: displayName,
            host: resolvedHost,
            port: port,
            scheme: scheme,
            url: resolvedURL
        )

        lock.lock()
        if published && activeConfig == nextConfig {
            lock.unlock()
            return
        }
        lock.unlock()

        stop()

        let txtData = NetService.data(
            fromTXTRecord: Self.buildTXTRecord(
                name: displayName,
                host: resolvedHost,
                port: port,
                scheme: scheme,
                url: resolvedURL
            )
        )

        lock.lock()
        generation &+= 1
        let workerGeneration = generation
        lock.unlock()

        let ready = DispatchSemaphore(value: 0)
        let worker = Thread { [weak self] in
            guard let self else {
                ready.signal()
                return
            }
            let rl = RunLoop.current
            let cfRL = rl.getCFRunLoop()
            let svc = NetService(
                domain: Self.serviceDomain,
                type: Self.serviceType,
                name: displayName,
                port: Int32(port)
            )

            self.lock.lock()
            guard self.generation == workerGeneration else {
                self.lock.unlock()
                ready.signal()
                return
            }
            self.runLoop = cfRL
            self.service = svc
            self.published = true
            self.activeConfig = nextConfig
            self.lock.unlock()

            svc.delegate = self
            svc.setTXTRecord(txtData)
            svc.schedule(in: rl, forMode: .common)
            svc.publish()
            ready.signal()

            CFRunLoopRun()

            svc.delegate = nil
            svc.stop()
            svc.remove(from: rl, forMode: .common)

            self.lock.lock()
            if self.generation == workerGeneration {
                self.thread = nil
                self.service = nil
                self.runLoop = nil
                self.published = false
                self.activeConfig = nil
            }
            self.lock.unlock()
        }
        worker.name = "TailRemote.DirectBonjour"

        lock.lock()
        let shouldStart = (generation == workerGeneration)
        if shouldStart {
            thread = worker
        }
        lock.unlock()

        guard shouldStart else { return }
        worker.start()
        _ = ready.wait(timeout: .now() + .seconds(2))
    }

    func stop() {
        lock.lock()
        generation &+= 1
        let activeThread = thread
        let activeRunLoop = runLoop
        let activeService = service
        thread = nil
        runLoop = nil
        service = nil
        published = false
        activeConfig = nil
        lock.unlock()

        if let activeRunLoop {
            let done = DispatchSemaphore(value: 0)
            CFRunLoopPerformBlock(activeRunLoop, CFRunLoopMode.commonModes.rawValue) {
                if let activeService {
                    activeService.delegate = nil
                    activeService.stop()
                    activeService.remove(from: .current, forMode: .common)
                }
                CFRunLoopStop(activeRunLoop)
                done.signal()
            }
            CFRunLoopWakeUp(activeRunLoop)
            if Thread.current != activeThread {
                _ = done.wait(timeout: .now() + .seconds(2))
            }
        }
    }

    var isAdvertising: Bool {
        lock.lock()
        defer { lock.unlock() }
        return published
    }

    func netService(_ sender: NetService, didNotPublish errorDict: [String: NSNumber]) {
        NSLog("TailRemote Bonjour: failed to publish %@", errorDict.description)
    }
}
