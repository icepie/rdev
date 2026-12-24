import Darwin
import Foundation

/// Deterministic, seeded local UDP relay that rewrites SDP loopback candidate ports
/// to route all WebRTC traffic (ICE/STUN/DTLS/SRTP/SRTCP/SCTP) through configurable
/// latency, jitter, packet loss, burst drops, and token-bucket/serialization bandwidth shaping.
final class UDPImpairmentProxy {
    struct Profile {
        var oneWayDelayMs: Double = 0
        var jitterMs: Double = 0
        var lossRate: Double = 0
        /// Forward (sender -> receiver) bottleneck link capacity in Mbps. Nil = unlimited.
        var forwardBandwidthMbps: Double? = nil
        /// Maximum queueing delay before tail-drop on a shaped link.
        var maxQueueDelayMs: Double = 120
        /// When true, random/burst loss only targets RTP/RTCP packets (RFC 7983 bytes 128..191)
        /// so ICE/DTLS handshakes stay deterministic while media & RTCP experience full loss.
        var lossMediaOnly: Bool = true

        static let cleanLAN = Profile()
    }

    struct Metrics {
        var packetsDroppedRandomForward: Int = 0
        var packetsDroppedBurstForward: Int = 0
        var lastBurstDroppedRTPTimestamp: UInt32? = nil
        var lastBurstDroppedSSRC: UInt32? = nil
        var lastBurstDroppedCount: Int = 0
        var packetsDroppedQueueForward: Int = 0
        /// Offered primary-video RTP bytes entering the proxy from sender (measured BEFORE any loss/queue drops).
        var senderToReceiverPrimaryVideoBytes: Int = 0
        var forwardRTPBytesBySSRC: [UInt32: Int] = [:]
        var totalQueueDelayMs: Double = 0
        var shapedPacketCount: Int = 0

        var avgQueueDelayMs: Double {
            shapedPacketCount > 0 ? totalQueueDelayMs / Double(shapedPacketCount) : 0
        }
    }

    private struct SplitMix64 {
        private var state: UInt64
        init(seed: UInt64) { self.state = seed }
        mutating func next() -> UInt64 {
            state &+= 0x9e3779b97f4a7c15
            var z = state
            z = (z ^ (z >> 30)) &* 0xbf58476d1ce4e5b9
            z = (z ^ (z >> 27)) &* 0x94d049bb133111eb
            return z ^ (z >> 31)
        }
        mutating func nextUnitDouble() -> Double {
            Double(next() >> 11) * (1.0 / Double(1 << 53))
        }
    }

    private static let queueKey = DispatchSpecificKey<UInt8>()

    private let queue = DispatchQueue(label: "MediaTransportTests.UDPImpairmentProxy", qos: .userInteractive)
    private let senderFacingFD: Int32
    private let receiverFacingFD: Int32
    let senderFacingPort: UInt16
    let receiverFacingPort: UInt16

    private var senderSource: DispatchSourceRead?
    private var receiverSource: DispatchSourceRead?
    private var senderPeerAddr: sockaddr_in?
    private var receiverPeerAddr: sockaddr_in?
    private var recvBuffer = [UInt8](repeating: 0, count: 65536)

    private var profile: Profile
    private var rng: SplitMix64
    private var primaryVideoSSRC: UInt32?
    private var lastForwardVideoRTPTimestamp: UInt32?
    private var armedNextTimestampBaseline: UInt32?
    private var armedNextTimestampTarget: UInt32?
    private var armedNextTimestampDropRemaining: Int = 0
    private var armedNextTimestampActive: Bool = false
    private var forwardNextFreeNs: UInt64 = 0
    private var forwardLastSendNs: UInt64 = 0
    private var reverseLastSendNs: UInt64 = 0
    private var sendErrorsForward: Int = 0
    private var metrics = Metrics()
    private var stopped = false

    init(profile: Profile = .cleanLAN, seed: UInt64 = 0x5441494C_52454D4F) throws {
        self.profile = profile
        self.rng = SplitMix64(seed: seed)
        let (sFD, sPort) = try Self.makeLoopbackUDPSocket()
        do {
            let (rFD, rPort) = try Self.makeLoopbackUDPSocket()
            self.senderFacingFD = sFD
            self.senderFacingPort = sPort
            self.receiverFacingFD = rFD
            self.receiverFacingPort = rPort
        } catch {
            Darwin.close(sFD)
            throw error
        }
        queue.setSpecific(key: Self.queueKey, value: 1)
        startReadSources()
    }

    deinit {
        // DispatchSource.cancel() is thread-safe and triggers each source's cancel handler
        // on `queue`, which closes the underlying FD without risking a `queue.sync` deadlock.
        senderSource?.cancel()
        receiverSource?.cancel()
    }

    func updateProfile(_ newProfile: Profile) {
        queue.sync {
            self.profile = newProfile
        }
    }

    /// Arms the proxy to wait for the next distinct forward RTP timestamp (e.g. a newly triggered
    /// forced keyframe) and drop up to `count` packets belonging to that timestamp.
    func dropNextNewVideoRTPTimestamp(count: Int) {
        queue.sync {
            self.armedNextTimestampBaseline = self.lastForwardVideoRTPTimestamp
            self.armedNextTimestampTarget = nil
            self.armedNextTimestampDropRemaining = max(1, count)
            self.armedNextTimestampActive = true
            self.metrics.lastBurstDroppedRTPTimestamp = nil
            self.metrics.lastBurstDroppedSSRC = nil
            self.metrics.lastBurstDroppedCount = 0
        }
    }

    func snapshotMetrics() -> Metrics {
        queue.sync { metrics }
    }

    func stop() {
        if DispatchQueue.getSpecific(key: Self.queueKey) != nil {
            stopLocked()
        } else {
            queue.sync {
                stopLocked()
            }
        }
    }

    private func stopLocked() {
        guard !stopped else { return }
        stopped = true
        senderSource?.cancel()
        receiverSource?.cancel()
        senderSource = nil
        receiverSource = nil
    }

    /// Rewrites receiver's offer SDP so that sender only sees the proxy's senderFacingPort on 127.0.0.1,
    /// and records receiver's real loopback UDP port.
    func rewriteOfferForSender(_ offerSDP: String) -> String {
        let (rewritten, discoveredPort) = Self.rewriteLoopbackCandidates(in: offerSDP, targetPort: senderFacingPort)
        if let port = discoveredPort {
            queue.sync {
                self.receiverPeerAddr = Self.makeLoopbackAddr(port: port)
            }
        }
        return rewritten
    }

    /// Rewrites sender's answer SDP so that receiver only sees the proxy's receiverFacingPort on 127.0.0.1,
    /// and records sender's real loopback UDP port.
    func rewriteAnswerForReceiver(_ answerSDP: String) -> String {
        let (rewritten, discoveredPort) = Self.rewriteLoopbackCandidates(in: answerSDP, targetPort: receiverFacingPort)
        if let port = discoveredPort {
            queue.sync {
                self.senderPeerAddr = Self.makeLoopbackAddr(port: port)
            }
        }
        return rewritten
    }

    // MARK: - Socket & Forwarding

    private func startReadSources() {
        let sFD = senderFacingFD
        let sSource = DispatchSource.makeReadSource(fileDescriptor: sFD, queue: queue)
        sSource.setEventHandler { [weak self] in
            self?.drainSocket(fd: sFD, isForward: true)
        }
        sSource.setCancelHandler {
            Darwin.close(sFD)
        }
        sSource.resume()
        senderSource = sSource

        let rFD = receiverFacingFD
        let rSource = DispatchSource.makeReadSource(fileDescriptor: rFD, queue: queue)
        rSource.setEventHandler { [weak self] in
            self?.drainSocket(fd: rFD, isForward: false)
        }
        rSource.setCancelHandler {
            Darwin.close(rFD)
        }
        rSource.resume()
        receiverSource = rSource
    }

    private func drainSocket(fd: Int32, isForward: Bool) {
        guard !stopped, fd >= 0 else { return }
        while true {
            var fromAddr = sockaddr_in()
            var fromLen = socklen_t(MemoryLayout<sockaddr_in>.size)
            let n = recvBuffer.withUnsafeMutableBytes { raw -> Int in
                guard let base = raw.baseAddress else { return -1 }
                return withUnsafeMutablePointer(to: &fromAddr) { addrPtr in
                    addrPtr.withMemoryRebound(to: sockaddr.self, capacity: 1) { saPtr in
                        Darwin.recvfrom(fd, base, raw.count, 0, saPtr, &fromLen)
                    }
                }
            }
            if n <= 0 { break }
            // Ignore STUN probes from non-loopback interfaces (sockets are bound to 127.0.0.1,
            // so sending back to a non-loopback IP fails with EADDRNOTAVAIL).
            guard fromAddr.sin_addr.s_addr == Self.loopbackAddrV4 else { continue }
            let packet = recvBuffer.withUnsafeBytes { raw in
                Data(bytes: raw.baseAddress!, count: n)
            }
            if isForward {
                senderPeerAddr = fromAddr
                handlePacket(packet, isForward: true)
            } else {
                receiverPeerAddr = fromAddr
                handlePacket(packet, isForward: false)
            }
        }
    }

    private func handlePacket(_ packet: Data, isForward: Bool) {
        guard let firstByte = packet.first else { return }
        let isRTPOrRTCP = firstByte >= 128 && firstByte <= 191

        if isForward {
            if let rtp = Self.rtpHeaderInfo(of: packet) {
                let updatedBytes = (metrics.forwardRTPBytesBySSRC[rtp.ssrc] ?? 0) + packet.count
                metrics.forwardRTPBytesBySSRC[rtp.ssrc] = updatedBytes
                if let currentPrimary = primaryVideoSSRC {
                    let currentPrimaryBytes = metrics.forwardRTPBytesBySSRC[currentPrimary] ?? 0
                    if updatedBytes >= currentPrimaryBytes {
                        primaryVideoSSRC = rtp.ssrc
                        metrics.senderToReceiverPrimaryVideoBytes = updatedBytes
                    } else {
                        metrics.senderToReceiverPrimaryVideoBytes = currentPrimaryBytes
                    }
                } else {
                    primaryVideoSSRC = rtp.ssrc
                    metrics.senderToReceiverPrimaryVideoBytes = updatedBytes
                }

                if rtp.ssrc == primaryVideoSSRC {
                    let rtpTS = rtp.timestamp
                    lastForwardVideoRTPTimestamp = rtpTS
                    if armedNextTimestampActive {
                        if armedNextTimestampTarget == nil {
                            if rtpTS != armedNextTimestampBaseline {
                                armedNextTimestampTarget = rtpTS
                                metrics.lastBurstDroppedRTPTimestamp = rtpTS
                                metrics.lastBurstDroppedSSRC = rtp.ssrc
                            }
                        }
                        if let target = armedNextTimestampTarget {
                            if rtpTS == target && armedNextTimestampDropRemaining > 0 {
                                armedNextTimestampDropRemaining -= 1
                                metrics.packetsDroppedBurstForward += 1
                                metrics.lastBurstDroppedCount += 1
                                if armedNextTimestampDropRemaining == 0 {
                                    armedNextTimestampActive = false
                                    armedNextTimestampTarget = nil
                                }
                                return
                            } else if rtpTS != target {
                                armedNextTimestampActive = false
                                armedNextTimestampTarget = nil
                                armedNextTimestampDropRemaining = 0
                            }
                        }
                    }
                }
            }
            if profile.lossRate > 0 && (!profile.lossMediaOnly || isRTPOrRTCP) {
                if rng.nextUnitDouble() < profile.lossRate {
                    metrics.packetsDroppedRandomForward += 1
                    return
                }
            }
        } else {
            // Apply symmetric random loss to reverse RTCP if configured, never breaking STUN/DTLS when lossMediaOnly is true.
            if profile.lossRate > 0 && (!profile.lossMediaOnly || isRTPOrRTCP) {
                if rng.nextUnitDouble() < profile.lossRate {
                    return
                }
            }
        }

        let nowNs = DispatchTime.now().uptimeNanoseconds
        var queueDelayNs: UInt64 = 0

        if isForward, let bwMbps = profile.forwardBandwidthMbps, bwMbps > 0 {
            let bits = Double(packet.count * 8)
            let txNs = UInt64((bits / (bwMbps * 1_000_000.0)) * 1_000_000_000.0)
            let startNs = max(nowNs, forwardNextFreeNs)
            let finishNs = startNs &+ txNs
            let projectedQueueDelayNs = finishNs &- nowNs
            let maxQueueNs = UInt64(profile.maxQueueDelayMs * 1_000_000.0)
            if projectedQueueDelayNs > maxQueueNs {
                metrics.packetsDroppedQueueForward += 1
                return
            }
            forwardNextFreeNs = finishNs
            queueDelayNs = projectedQueueDelayNs
            metrics.totalQueueDelayMs += Double(queueDelayNs) / 1_000_000.0
            metrics.shapedPacketCount += 1
        }

        let jitterOffsetMs = profile.jitterMs > 0
            ? (rng.nextUnitDouble() * 2.0 - 1.0) * profile.jitterMs
            : 0.0
        let propDelayMs = max(0.0, profile.oneWayDelayMs + jitterOffsetMs)
        let totalDelayNs = queueDelayNs &+ UInt64(propDelayMs * 1_000_000.0)

        if totalDelayNs == 0 {
            sendPacket(packet, isForward: isForward)
        } else {
            let rawTargetNs = nowNs &+ totalDelayNs
            let scheduledNs: UInt64
            if isForward {
                scheduledNs = max(rawTargetNs, forwardLastSendNs)
                forwardLastSendNs = scheduledNs
            } else {
                scheduledNs = max(rawTargetNs, reverseLastSendNs)
                reverseLastSendNs = scheduledNs
            }
            let deadline = DispatchTime(uptimeNanoseconds: scheduledNs)
            queue.asyncAfter(deadline: deadline) { [weak self] in
                self?.sendPacket(packet, isForward: isForward)
            }
        }
    }

    private func sendPacket(_ packet: Data, isForward: Bool) {
        guard !stopped else { return }
        let outFD = isForward ? receiverFacingFD : senderFacingFD
        guard var dest = isForward ? receiverPeerAddr : senderPeerAddr else { return }
        let sent = packet.withUnsafeBytes { raw -> Int in
            guard let base = raw.baseAddress else { return -1 }
            return withUnsafePointer(to: &dest) { addrPtr in
                addrPtr.withMemoryRebound(to: sockaddr.self, capacity: 1) { saPtr in
                    Darwin.sendto(outFD, base, packet.count, 0, saPtr, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
        }
        if sent <= 0, isForward {
            sendErrorsForward += 1
            if sendErrorsForward <= 5 {
                let err = errno
                NSLog("UDPImpairmentProxy sendto error #%d: errno=%d (%s) len=%d destPort=%u",
                      sendErrorsForward, err, strerror(err), packet.count, UInt16(bigEndian: dest.sin_port))
            }
        }
    }

    // MARK: - Helpers

    private static func rtpHeaderInfo(of packet: Data) -> (timestamp: UInt32, ssrc: UInt32)? {
        guard packet.count >= 12 else { return nil }
        let b0 = packet[packet.startIndex]
        guard b0 >= 128 && b0 <= 191 else { return nil }
        let b1 = packet[packet.startIndex + 1]
        // RFC 5761: RTCP packet types occupy 192..223 in byte 1.
        if b1 >= 192 && b1 <= 223 { return nil }
        let i4 = packet.startIndex + 4
        let ts = (UInt32(packet[i4]) << 24)
            | (UInt32(packet[i4 + 1]) << 16)
            | (UInt32(packet[i4 + 2]) << 8)
            | UInt32(packet[i4 + 3])
        let i8 = packet.startIndex + 8
        let ssrc = (UInt32(packet[i8]) << 24)
            | (UInt32(packet[i8 + 1]) << 16)
            | (UInt32(packet[i8 + 2]) << 8)
            | UInt32(packet[i8 + 3])
        return (ts, ssrc)
    }

    private static func makeLoopbackUDPSocket() throws -> (Int32, UInt16) {
        let fd = Darwin.socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)
        guard fd >= 0 else { throw NSError(domain: NSPOSIXErrorDomain, code: Int(errno)) }

        var flags = Darwin.fcntl(fd, F_GETFL, 0)
        flags |= O_NONBLOCK
        _ = Darwin.fcntl(fd, F_SETFL, flags)

        // macOS defaults UDP SO_SNDBUF to net.inet.udp.maxdgram (9216 B), which overflows on
        // multi-packet video frames. Request the largest supported buffer size (step down if capped).
        for opt in [SO_RCVBUF, SO_SNDBUF] {
            for size in [1_048_576, 524_288, 262_144, 131_072] as [Int32] {
                var val = size
                if Darwin.setsockopt(fd, SOL_SOCKET, opt, &val, socklen_t(MemoryLayout<Int32>.size)) == 0 {
                    break
                }
            }
        }

        var addr = makeLoopbackAddr(port: 0)
        let bound = withUnsafePointer(to: &addr) { addrPtr in
            addrPtr.withMemoryRebound(to: sockaddr.self, capacity: 1) { saPtr in
                Darwin.bind(fd, saPtr, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard bound == 0 else {
            let err = errno
            Darwin.close(fd)
            throw NSError(domain: NSPOSIXErrorDomain, code: Int(err))
        }

        var assigned = sockaddr_in()
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        _ = withUnsafeMutablePointer(to: &assigned) { addrPtr in
            addrPtr.withMemoryRebound(to: sockaddr.self, capacity: 1) { saPtr in
                Darwin.getsockname(fd, saPtr, &len)
            }
        }
        return (fd, UInt16(bigEndian: assigned.sin_port))
    }

    private static let loopbackAddrV4: in_addr_t = inet_addr("127.0.0.1")

    private static func makeLoopbackAddr(port: UInt16) -> sockaddr_in {
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        addr.sin_addr = in_addr(s_addr: loopbackAddrV4)
        return addr
    }

    private static func rewriteLoopbackCandidates(in sdp: String, targetPort: UInt16) -> (String, UInt16?) {
        var discoveredPort: UInt16?
        let lines = sdp.components(separatedBy: .newlines).filter { !$0.isEmpty }
        var out: [String] = []
        out.reserveCapacity(lines.count)
        for line in lines {
            guard line.hasPrefix("a=candidate:") else {
                out.append(line)
                continue
            }
            var parts = line.split(separator: " ", omittingEmptySubsequences: false).map(String.init)
            // a=candidate:<foundation> <component> <proto> <priority> <ip> <port> typ <type> ...
            guard parts.count >= 6 else { continue }
            let proto = parts[2].lowercased()
            let ip = parts[4]
            guard proto == "udp", ip == "127.0.0.1" else { continue }
            if discoveredPort == nil, let port = UInt16(parts[5]) {
                discoveredPort = port
            }
            parts[5] = String(targetPort)
            out.append(parts.joined(separator: " "))
        }
        return (out.joined(separator: "\r\n") + "\r\n", discoveredPort)
    }
}
