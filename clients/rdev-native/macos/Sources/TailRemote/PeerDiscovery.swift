import Foundation

struct DesktopPeer: Sendable, Equatable {
    let id: String
    let name: String
    let hostName: String?
    let available: Bool
    let latencyMs: Int?
    let networkPath: String?
    let viewing: Bool
    let deviceType: String?
    let url: URL?
    let lan: [LANInterface]
    let lastSeen: Date?

    var primaryLAN: LANInterface? { lan.first }
    var canWake: Bool { !lan.isEmpty }

    init(
        id: String,
        name: String,
        hostName: String? = nil,
        available: Bool,
        latencyMs: Int? = nil,
        networkPath: String? = nil,
        viewing: Bool = false,
        deviceType: String? = nil,
        url: URL? = nil,
        lan: [LANInterface] = [],
        lastSeen: Date? = nil
    ) {
        self.id = id
        self.name = name
        self.hostName = hostName
        self.available = available
        self.latencyMs = latencyMs
        self.networkPath = networkPath
        self.viewing = viewing
        self.deviceType = deviceType
        self.url = url
        self.lan = lan
        self.lastSeen = lastSeen
    }
}

struct ReverseControlActive: Error {}

enum PeerDiscovery {
    private static let directSession: URLSession = {
        let config = URLSessionConfiguration.ephemeral
        config.connectionProxyDictionary = [:]
        return URLSession(configuration: config)
    }()

    static func probeViewing(url: URL, completion: @escaping @Sendable (Bool?) -> Void) {
        let request = URLRequest(url: url.appendingPathComponent("api/device"),
                                 cachePolicy: .reloadIgnoringLocalCacheData,
                                 timeoutInterval: 1.5)
        directSession.dataTask(with: request) { data, response, _ in
            guard let data,
                  (response as? HTTPURLResponse)?.statusCode == 200,
                  let dict = try? JSONObject.decode(data),
                  dict["service"] as? String == "tailremote" else {
                completion(nil)
                return
            }
            completion(JSONObject.bool(dict, "viewing") ?? false)
        }.resume()
    }

    static func checkControlDirection(
        _ viewer: TSAccess.Node,
        switchDirection: Bool,
        completion: @escaping @Sendable (Error?) -> Void
    ) {
        guard ["macOS", "windows", "linux"].contains(viewer.OS), let url = viewer.url else {
            completion(nil)
            return
        }
        var request = URLRequest(url: url.appendingPathComponent("api/control-state"),
                                 cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 3)
        if switchDirection {
            request.httpMethod = "POST"
            request.setValue(url.absoluteString, forHTTPHeaderField: "Origin")
        }
        directSession.dataTask(with: request) { data, response, _ in
            guard let data,
                  (response as? HTTPURLResponse)?.statusCode == 200,
                  let dict = try? JSONObject.decode(data),
                  let viewing = JSONObject.bool(dict, "viewing") else {
                completion(nil)
                return
            }
            completion((viewing && !switchDirection) ? ReverseControlActive() : nil)
        }.resume()
    }

    // Matches Tailscale util/dnsname/dnsname.go (SanitizeHostname / SanitizeLabel):
    // https://github.com/tailscale/tailscale/blob/main/util/dnsname/dnsname.go
    static func sanitizeTailscaleHostname(_ hostname: String) -> String {
        var trimmed = hostname
        for suffix in [".local", ".localdomain", ".lan"] where trimmed.hasSuffix(suffix) {
            trimmed.removeLast(suffix.count)
        }
        let bytes = Array(trimmed.utf8)
        var start = 0
        var end = min(bytes.count, 63)

        @inline(__always)
        func isAlnum(_ b: UInt8) -> Bool {
            (b >= 97 && b <= 122) || (b >= 65 && b <= 90) || (b >= 48 && b <= 57)
        }
        @inline(__always)
        func isSeparator(_ b: UInt8) -> Bool {
            b == 32 || b == 46 || b == 64 || b == 95
        }
        @inline(__always)
        func toLower(_ b: UInt8) -> UInt8 {
            (b >= 65 && b <= 90) ? (b + 32) : b
        }

        while start < end && !isAlnum(bytes[start]) { start += 1 }
        while start < end && !isAlnum(bytes[end - 1]) { end -= 1 }
        guard start < end else { return "" }

        var out: [UInt8] = []
        out.reserveCapacity(end - start)
        for i in start..<end {
            let b = bytes[i]
            let boundary = (i == start) || (i == end - 1)
            if !boundary && isSeparator(b) {
                out.append(45)
            } else if isAlnum(b) || b == 45 {
                out.append(toLower(b))
            }
        }
        return String(decoding: out, as: UTF8.self)
    }

    static func firstDNSLabel(_ dnsName: String) -> String {
        let trimmed = dnsName
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .trimmingCharacters(in: CharacterSet(charactersIn: "."))
        guard !trimmed.isEmpty else { return "" }
        let label = trimmed.split(separator: ".", maxSplits: 1, omittingEmptySubsequences: false).first.map(String.init) ?? ""
        var out: [UInt8] = []
        out.reserveCapacity(label.utf8.count)
        for b in label.utf8 {
            out.append((b >= 65 && b <= 90) ? (b + 32) : b)
        }
        return String(decoding: out, as: UTF8.self)
    }

    private static func isUsableDisplayName(_ name: String) -> Bool {
        var hasNonSpace = false
        for b in name.utf8 {
            if b < 0x20 || b == 0x7F { return false }
            if b != 0x20 { hasNonSpace = true }
        }
        return hasNonSpace
    }

    private static func matchesSanitizedHostname(_ dnsLabel: String, sanitized: String) -> Bool {
        guard !dnsLabel.isEmpty, !sanitized.isEmpty else { return false }
        if dnsLabel == sanitized { return true }
        let dnsBytes = Array(dnsLabel.utf8)
        let sanBytes = Array(sanitized.utf8)
        guard dnsBytes.count > sanBytes.count + 1,
              dnsBytes[sanBytes.count] == 45 else { return false }
        for i in 0..<sanBytes.count where dnsBytes[i] != sanBytes[i] {
            return false
        }
        for i in (sanBytes.count + 1)..<dnsBytes.count {
            if dnsBytes[i] < 48 || dnsBytes[i] > 57 { return false }
        }
        return true
    }

    static func resolvePeerDisplayName(
        hostName: String,
        dnsName: String,
        tailscaleHostName: String? = nil
    ) -> String {
        let dnsLabel = firstDNSLabel(dnsName)
        let primary = isUsableDisplayName(hostName) ? hostName : ""
        let fallbackHost = tailscaleHostName.flatMap { isUsableDisplayName($0) ? $0 : nil } ?? ""
        let candidate = !primary.isEmpty ? primary : fallbackHost

        if dnsLabel.isEmpty {
            return !candidate.isEmpty ? candidate : dnsName
        }
        if !candidate.isEmpty {
            if matchesSanitizedHostname(dnsLabel, sanitized: sanitizeTailscaleHostname(candidate)) {
                return candidate
            }
            if !fallbackHost.isEmpty, fallbackHost != candidate,
               matchesSanitizedHostname(dnsLabel, sanitized: sanitizeTailscaleHostname(fallbackHost)) {
                return candidate
            }
        }
        return dnsLabel
    }

    private static func sortedPeers(_ peers: [DesktopPeer]) -> [DesktopPeer] {
        peers.insertionSorted {
            if $0.available != $1.available { return $0.available }
            return $0.name.localizedStandardCompare($1.name) == .orderedAscending
        }
    }

    @inline(never)
    private static func parseOnlinePeer(
        data: Data, response: URLResponse, node: TSAccess.Node, url: URL,
        cached: CachedPeerWOL?, latencyMs: Int
    ) -> DesktopPeer? {
        guard (response as? HTTPURLResponse)?.statusCode == 200,
              let dict = try? JSONObject.decode(data),
              dict["service"] as? String == "tailremote" else { return nil }
        let rawName = dict["name"] as? String ?? ""
        let name = resolvePeerDisplayName(hostName: rawName, dnsName: node.DNSName, tailscaleHostName: node.HostName)
        guard !name.isEmpty else { return nil }
        let viewing = JSONObject.bool(dict, "viewing") ?? false
        let deviceType = dict["deviceType"] as? String
        let lan = ((dict["lan"] as? [[String: Any]]) ?? []).compactMap(LANInterface.init(dictionary:))
        return DesktopPeer(id: node.ID, name: name, hostName: rawName.isEmpty ? nil : rawName, available: true,
                           latencyMs: latencyMs, networkPath: node.activeNetworkPath,
                           viewing: viewing, deviceType: deviceType, url: url,
                           lan: lan.isEmpty ? (cached?.lan ?? []) : lan)
    }

    static func parseRFC3339(_ raw: String?) -> Date? {
        guard let raw, !raw.isEmpty else { return nil }
        let b = Array(raw.utf8)
        guard b.count >= 20, b[4] == 45, b[7] == 45, (b[10] == 84 || b[10] == 116 || b[10] == 32),
              b[13] == 58, b[16] == 58 else { return nil }
        func num(_ i: Int, _ len: Int) -> Int? {
            guard i + len <= b.count else { return nil }
            var v = 0
            for k in i..<(i + len) {
                let d = Int(b[k]) - 48
                guard d >= 0 && d <= 9 else { return nil }
                v = v * 10 + d
            }
            return v
        }
        guard let year = num(0, 4), year >= 2000,
              let mon = num(5, 2), (1...12).contains(mon),
              let day = num(8, 2), (1...31).contains(day),
              let hour = num(11, 2), (0...23).contains(hour),
              let min = num(14, 2), (0...59).contains(min),
              let sec = num(17, 2), (0...60).contains(sec) else { return nil }
        var idx = 19
        if idx < b.count && b[idx] == 46 {
            idx += 1
            while idx < b.count && b[idx] >= 48 && b[idx] <= 57 { idx += 1 }
        }
        var tzOffset = 0
        guard idx < b.count else { return nil }
        if b[idx] == 90 || b[idx] == 122 {
            idx += 1
        } else if b[idx] == 43 || b[idx] == 45 {
            let sign = b[idx] == 43 ? 1 : -1
            guard idx + 6 <= b.count, b[idx + 3] == 58,
                  let tzh = num(idx + 1, 2), let tzm = num(idx + 4, 2) else { return nil }
            tzOffset = sign * (tzh * 3600 + tzm * 60)
            idx += 6
        } else {
            return nil
        }
        guard idx == b.count else { return nil }
        var t = tm()
        t.tm_year = Int32(year - 1900)
        t.tm_mon = Int32(mon - 1)
        t.tm_mday = Int32(day)
        t.tm_hour = Int32(hour)
        t.tm_min = Int32(min)
        t.tm_sec = Int32(sec)
        let epoch = timegm(&t)
        guard epoch > 0 else { return nil }
        return Date(timeIntervalSince1970: TimeInterval(epoch - tzOffset))
    }

    @inline(never)
    static func offlinePeer(node: TSAccess.Node, cached: CachedPeerWOL?, recent: [String: String]) -> DesktopPeer? {
        let lastSeen = parseRFC3339(node.LastSeen)
        let recentHost = recent[node.ID].flatMap { $0.isEmpty ? nil : $0 }
        if let cached {
            let rawHost = recentHost ?? cached.hostName
                ?? ((node.DNSName.isEmpty && (node.HostName ?? "").isEmpty) ? cached.name : "")
            let name = resolvePeerDisplayName(
                hostName: rawHost,
                dnsName: node.DNSName,
                tailscaleHostName: node.HostName
            )
            return DesktopPeer(id: node.ID, name: name, hostName: cached.hostName, available: false,
                               deviceType: cached.deviceType, url: node.url, lan: cached.lan, lastSeen: lastSeen)
        }
        return recent[node.ID].map {
            let name = resolvePeerDisplayName(hostName: $0, dnsName: node.DNSName, tailscaleHostName: node.HostName)
            return DesktopPeer(id: node.ID, name: name, hostName: $0.isEmpty ? nil : $0, available: false, url: node.url, lastSeen: lastSeen)
        }
    }

    @inline(never)
    private static func finalizeDiscoveredPeers(
        probed: [DesktopPeer], latestNodes: [TSAccess.Node], wolCacheURL: URL
    ) -> [DesktopPeer] {
        var latestByID: [String: TSAccess.Node] = [:]
        for n in latestNodes { latestByID[n.ID] = n }
        let finalPeers = sortedPeers(probed.map { peer in
            guard peer.available, let node = latestByID[peer.id] else { return peer }
            return DesktopPeer(id: peer.id, name: peer.name, hostName: peer.hostName, available: true,
                               latencyMs: peer.latencyMs, networkPath: node.activeNetworkPath ?? peer.networkPath,
                               viewing: peer.viewing, deviceType: peer.deviceType, url: peer.url ?? node.url,
                               lan: peer.lan)
        })
        WakeOnLAN.cacheOnlinePeers(finalPeers, to: wolCacheURL)
        return finalPeers
    }

    static func discoverSync(
        recent: [String: String],
        nodes prefetchedNodes: [TSAccess.Node]? = nil,
        wolCacheURL: URL = SettingsStore.defaultURL
    ) throws -> [DesktopPeer] {
        final class Box: @unchecked Sendable {
            var result: Result<[DesktopPeer], Error>?
        }
        let box = Box()
        let sem = DispatchSemaphore(value: 0)
        discover(recent: recent, nodes: prefetchedNodes, wolCacheURL: wolCacheURL) { res in
            box.result = res
            sem.signal()
        }
        sem.wait()
        return try box.result!.get()
    }

    static func discover(
        recent: [String: String],
        nodes prefetchedNodes: [TSAccess.Node]? = nil,
        wolCacheURL: URL = SettingsStore.defaultURL,
        onPartial: (@Sendable ([DesktopPeer]) -> Void)? = nil,
        completion: @escaping @Sendable (Result<[DesktopPeer], Error>) -> Void
    ) {
        DispatchQueue.global(qos: .utility).async {
            let nodes: [TSAccess.Node]
            if let prefetchedNodes {
                nodes = prefetchedNodes
            } else {
                do {
                    nodes = try TSAccess.peersSync()
                } catch {
                    completion(.failure(error))
                    return
                }
            }
            let desktopNodes = nodes.filter { ["macOS", "windows", "linux"].contains($0.OS) }
            let cachedWOL = WakeOnLAN.loadCachedPeers(from: wolCacheURL)
            final class Collector: @unchecked Sendable {
                let lock = NSLock()
                var peers: [DesktopPeer] = []
            }
            let collector = Collector()
            let group = DispatchGroup()

            let record: @Sendable (DesktopPeer?) -> Void = { peer in
                guard let peer else { return }
                let partialSnapshot: [DesktopPeer]? = collector.lock.withLock {
                    collector.peers.append(peer)
                    return (peer.available && onPartial != nil) ? sortedPeers(collector.peers) : nil
                }
                if let partialSnapshot {
                    onPartial?(partialSnapshot)
                }
            }

            for node in desktopNodes {
                let cached = cachedWOL[node.ID]
                if node.Online, let url = node.url {
                    group.enter()
                    let request = URLRequest(url: url.appendingPathComponent("api/device"),
                                             cachePolicy: .reloadIgnoringLocalCacheData,
                                             timeoutInterval: 2)
                    let started = CFAbsoluteTimeGetCurrent()
                    directSession.dataTask(with: request) { data, response, _ in
                        if let data, let response {
                            let ms = max(1, Int(((CFAbsoluteTimeGetCurrent() - started) * 1000).rounded()))
                            if let peer = parseOnlinePeer(data: data, response: response, node: node, url: url, cached: cached, latencyMs: ms) {
                                if ms > 100, onPartial == nil {
                                    let warmStart = CFAbsoluteTimeGetCurrent()
                                    directSession.dataTask(with: request) { _, warmResp, _ in
                                        var finalPeer = peer
                                        if (warmResp as? HTTPURLResponse)?.statusCode == 200 {
                                            let warmMs = max(1, Int(((CFAbsoluteTimeGetCurrent() - warmStart) * 1000).rounded()))
                                            finalPeer = DesktopPeer(id: peer.id, name: peer.name, hostName: peer.hostName, available: true,
                                                                    latencyMs: warmMs, networkPath: peer.networkPath,
                                                                    viewing: peer.viewing, deviceType: peer.deviceType,
                                                                    url: peer.url, lan: peer.lan)
                                        }
                                        record(finalPeer)
                                        group.leave()
                                    }.resume()
                                    return
                                }
                                record(peer)
                                group.leave()
                                return
                            }
                        }
                        record(offlinePeer(node: node, cached: cached, recent: recent))
                        group.leave()
                    }.resume()
                } else {
                    record(offlinePeer(node: node, cached: cached, recent: recent))
                }
            }

            group.notify(queue: DispatchQueue.global(qos: .utility)) {
                let probed = collector.lock.withLock { collector.peers }
                let latestNodes: [TSAccess.Node]
                if probed.contains(where: \.available), let latest = try? TSAccess.peersSync() {
                    latestNodes = latest
                } else {
                    latestNodes = nodes
                }
                completion(.success(finalizeDiscoveredPeers(probed: probed, latestNodes: latestNodes, wolCacheURL: wolCacheURL)))
            }
        }
    }

    static func peersJSONPayload(peers: [DesktopPeer], nodes: [TSAccess.Node]) -> [[String: Any]] {
        let nodesByID = Dictionary(uniqueKeysWithValues: nodes.map { ($0.ID, $0) })
        return peers.map { peer in
            let node = nodesByID[peer.id]
            let dns = (node?.DNSName ?? "").trimmingCharacters(in: CharacterSet(charactersIn: "."))
            let urlStr = peer.url?.absoluteString ?? (dns.isEmpty ? "" : "https://\(dns):\(TSAccess.remotePort)")
            var row: [String: Any] = [
                "id": peer.id,
                "name": peer.name,
                "dns": dns,
                "os": node?.OS ?? "",
                "url": urlStr,
                "deviceType": peer.deviceType ?? "laptop",
                "available": peer.available,
                "canWake": peer.canWake,
                "viewing": peer.viewing,
            ]
            if let primary = peer.primaryLAN {
                row["mac"] = primary.mac
                row["broadcast"] = primary.broadcast
                row["subnet"] = primary.subnet
            }
            if let latencyMs = peer.latencyMs {
                row["latencyMs"] = latencyMs
            }
            if let networkPath = peer.networkPath, !networkPath.isEmpty {
                row["networkPath"] = networkPath
            }
            if let lastSeen = node?.LastSeen, !lastSeen.isEmpty {
                row["lastSeen"] = lastSeen
            }
            return row
        }
    }

    static func discoverJSONPayload(
        nodes: [TSAccess.Node],
        wolCacheURL: URL = SettingsStore.defaultURL
    ) async throws -> [[String: Any]] {
        guard !nodes.isEmpty else { return [] }
        let peers: [DesktopPeer] = try await withCheckedThrowingContinuation { cont in
            discover(recent: [:], nodes: nodes, wolCacheURL: wolCacheURL) { result in
                cont.resume(with: result)
            }
        }
        return peersJSONPayload(peers: peers, nodes: nodes)
    }
}
