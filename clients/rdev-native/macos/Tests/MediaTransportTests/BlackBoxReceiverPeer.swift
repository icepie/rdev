import Foundation
import WebRTC

func waitUntil(
    timeoutSeconds: Double = 5.0,
    pollMs: Int = 20,
    _ condition: () -> Bool
) async -> Bool {
    let deadline = Date().addingTimeInterval(timeoutSeconds)
    while Date() < deadline {
        if condition() { return true }
        try? await Task.sleep(for: .milliseconds(pollMs))
    }
    return condition()
}

func waitForValue<T>(
    timeoutSeconds: Double = 5.0,
    pollMs: Int = 20,
    _ fetch: () -> T?
) async -> T? {
    let deadline = Date().addingTimeInterval(timeoutSeconds)
    while Date() < deadline {
        if let value = fetch() { return value }
        try? await Task.sleep(for: .milliseconds(pollMs))
    }
    return fetch()
}

struct ReceiverInboundStats {
    var videoKeyFramesDecoded: Int = 0
    var videoPacketsLost: Int = 0
    var videoBytesReceived: Int = 0
    var videoCodecMime: String = ""
    var audioPacketsReceived: Int = 0
    var audioBytesReceived: Int = 0
    var audioTotalSamplesReceived: Int = 0
    var audioCodecMime: String = ""
}

/// Independent black-box WebRTC receiver peer modeled after TailRemote's browser viewer:
/// recvonly video (+ optional recvonly audio) + reliable ordered "input" DataChannel.
final class BlackBoxReceiverPeer: NSObject, RTCPeerConnectionDelegate, RTCDataChannelDelegate {
    static let sharedAudioDevice = SilentReceiverAudioDevice()

    private static let sharedFactory: RTCPeerConnectionFactory = {
        RTCInitializeSSL()
        let factory = RTCPeerConnectionFactory(
            encoderFactory: nil,
            decoderFactory: ReceiverVideoDecoderFactory(),
            audioDevice: sharedAudioDevice
        )
        let opts = RTCPeerConnectionFactoryOptions()
        opts.ignoreLoopbackNetworkAdapter = false
        opts.ignoreVPNNetworkAdapter = false
        factory.setOptions(opts)
        return factory
    }()

    private var peer: RTCPeerConnection!
    private var dataChannel: RTCDataChannel?
    let videoCollector = VideoFrameCollector()

    private let lock = NSLock()
    private var _isConnected = false
    private var _isDataChannelOpen = false
    private var _receivedMessages: [String] = []
    private var _gatheringComplete = false
    private var _gatherWaiters: [CheckedContinuation<Void, Never>] = []
    private var _remoteVideoTrack: RTCVideoTrack?
    private var _audioTransceiver: RTCRtpTransceiver?

    override init() {
        super.init()
        let config = RTCConfiguration()
        config.sdpSemantics = .unifiedPlan
        config.tcpCandidatePolicy = .disabled
        let constraints = RTCMediaConstraints(mandatoryConstraints: nil, optionalConstraints: nil)
        self.peer = Self.sharedFactory.peerConnection(with: config, constraints: constraints, delegate: self)!
    }

    var isConnected: Bool { lock.withLock { _isConnected } }
    var isDataChannelOpen: Bool { lock.withLock { _isDataChannelOpen } }
    var receivedMessages: [String] { lock.withLock { _receivedMessages } }

    func createInitialOffer(preferredCodec: String? = "H264", audio: Bool = false) async throws -> String {
        let videoInit = RTCRtpTransceiverInit()
        videoInit.direction = .recvOnly
        guard let videoTransceiver = peer.addTransceiver(of: .video, init: videoInit) else {
            throw NSError(domain: "BlackBoxReceiverPeer", code: 1, userInfo: [NSLocalizedDescriptionKey: "Failed to add video transceiver"])
        }

        if let preferredCodec {
            let target = preferredCodec.uppercased()
            let caps = Self.sharedFactory.rtpReceiverCapabilities(forKind: "video").codecs
            let primary = caps.filter { $0.name.uppercased() == target }
            let aux = caps.filter { ["rtx", "red", "ulpfec", "flexfec-03"].contains($0.name.lowercased()) }
            let rest = caps.filter { !primary.contains($0) && !aux.contains($0) }
            try videoTransceiver.setCodecPreferences(primary + aux + rest, error: ())
        }

        if audio {
            let audioInit = RTCRtpTransceiverInit()
            audioInit.direction = .recvOnly
            _audioTransceiver = peer.addTransceiver(of: .audio, init: audioInit)
        }

        let dcConfig = RTCDataChannelConfiguration()
        dcConfig.isOrdered = true
        guard let dc = peer.dataChannel(forLabel: "input", configuration: dcConfig) else {
            throw NSError(domain: "BlackBoxReceiverPeer", code: 2, userInfo: [NSLocalizedDescriptionKey: "Failed to create input DataChannel"])
        }
        dc.delegate = self
        self.dataChannel = dc

        let offer = try await peer.offer(for: RTCMediaConstraints(mandatoryConstraints: nil, optionalConstraints: nil))
        let stereoOffer = RTCSessionDescription(type: offer.type, sdp: Self.withOpusStereo(offer.sdp))
        lock.withLock { _gatheringComplete = false }
        try await peer.setLocalDescription(stereoOffer)
        await waitForGathering(timeoutSeconds: 3.0)
        guard let localSDP = peer.localDescription?.sdp else {
            throw NSError(domain: "BlackBoxReceiverPeer", code: 3, userInfo: [NSLocalizedDescriptionKey: "Missing local offer SDP"])
        }
        return localSDP
    }

    func createAudioRenegotiationOffer() async throws -> String {
        if _audioTransceiver == nil {
            let audioInit = RTCRtpTransceiverInit()
            audioInit.direction = .recvOnly
            _audioTransceiver = peer.addTransceiver(of: .audio, init: audioInit)
        }
        let offer = try await peer.offer(for: RTCMediaConstraints(mandatoryConstraints: nil, optionalConstraints: nil))
        let stereoOffer = RTCSessionDescription(type: offer.type, sdp: Self.withOpusStereo(offer.sdp))
        try await peer.setLocalDescription(stereoOffer)
        guard let localSDP = peer.localDescription?.sdp else {
            throw NSError(domain: "BlackBoxReceiverPeer", code: 4, userInfo: [NSLocalizedDescriptionKey: "Missing renegotiation offer SDP"])
        }
        return localSDP
    }

    private static func withOpusStereo(_ sdp: String) -> String {
        let lines = sdp.components(separatedBy: "\r\n")
        var opusPT: String?
        for line in lines where line.hasPrefix("a=rtpmap:") && line.lowercased().contains("opus/48000/2") {
            opusPT = String(line.dropFirst("a=rtpmap:".count).prefix { $0 != " " })
            break
        }
        guard let pt = opusPT else { return sdp }
        let fmtpPrefix = "a=fmtp:\(pt) "
        var updated = false
        let mapped = lines.map { line -> String in
            guard line.hasPrefix(fmtpPrefix) else { return line }
            updated = true
            return line.contains("stereo=") ? line : "\(line);stereo=1"
        }
        if updated { return mapped.joined(separator: "\r\n") }
        return sdp
    }

    func applyAnswer(_ sdp: String) async throws {
        try await peer.setRemoteDescription(RTCSessionDescription(type: .answer, sdp: sdp))
    }

    @discardableResult
    func sendDataChannelText(_ text: String) -> Bool {
        guard let dc = dataChannel, dc.readyState == .open else { return false }
        return dc.sendData(RTCDataBuffer(data: Data(text.utf8), isBinary: false))
    }

    func waitUntilConnected(timeoutSeconds: Double = 5.0) async -> Bool {
        await waitUntil(timeoutSeconds: timeoutSeconds) { isConnected }
    }

    func waitUntilDataChannelOpen(timeoutSeconds: Double = 5.0) async -> Bool {
        await waitUntil(timeoutSeconds: timeoutSeconds) { isDataChannelOpen }
    }

    func waitForMessage(where predicate: (String) -> Bool, timeoutSeconds: Double = 5.0) async -> String? {
        await waitForValue(timeoutSeconds: timeoutSeconds) { receivedMessages.first(where: predicate) }
    }

    func waitForDecodedFrames(atLeast target: Int, timeoutSeconds: Double = 5.0) async -> Bool {
        await waitUntil(timeoutSeconds: timeoutSeconds) { videoCollector.snapshot().count >= target }
    }

    func readInboundStats() async -> ReceiverInboundStats {
        let report = await peer.statistics()
        var out = ReceiverInboundStats()
        for stat in report.statistics.values where stat.type == "inbound-rtp" {
            let kind = stat.values["kind"] as? String
            let codecMime: String = {
                guard let codecId = stat.values["codecId"] as? String,
                      let mime = report.statistics[codecId]?.values["mimeType"] as? String else { return "" }
                return mime
            }()
            if kind == "video" {
                out.videoKeyFramesDecoded = (stat.values["keyFramesDecoded"] as? NSNumber)?.intValue ?? 0
                out.videoPacketsLost = (stat.values["packetsLost"] as? NSNumber)?.intValue ?? 0
                out.videoBytesReceived = (stat.values["bytesReceived"] as? NSNumber)?.intValue ?? 0
                out.videoCodecMime = codecMime
            } else if kind == "audio" {
                out.audioPacketsReceived = (stat.values["packetsReceived"] as? NSNumber)?.intValue ?? 0
                out.audioBytesReceived = (stat.values["bytesReceived"] as? NSNumber)?.intValue ?? 0
                out.audioTotalSamplesReceived = (stat.values["totalSamplesReceived"] as? NSNumber)?.intValue ?? 0
                out.audioCodecMime = codecMime
            }
        }
        return out
    }

    func close() {
        lock.withLock {
            _remoteVideoTrack?.remove(videoCollector)
            _remoteVideoTrack = nil
            let waiters = _gatherWaiters
            _gatherWaiters.removeAll()
            for w in waiters { w.resume() }
        }
        dataChannel?.delegate = nil
        dataChannel?.close()
        dataChannel = nil
        peer.close()
    }

    private func finishGathering() {
        let waiters = lock.withLock { () -> [CheckedContinuation<Void, Never>] in
            _gatheringComplete = true
            let w = _gatherWaiters
            _gatherWaiters.removeAll()
            return w
        }
        for w in waiters { w.resume() }
    }

    private func waitForGathering(timeoutSeconds: Double) async {
        if lock.withLock({ _gatheringComplete }) || peer.iceGatheringState == .complete { return }
        await withTaskGroup(of: Void.self) { group in
            group.addTask {
                await withCheckedContinuation { continuation in
                    let alreadyDone = self.lock.withLock { () -> Bool in
                        if self._gatheringComplete { return true }
                        self._gatherWaiters.append(continuation)
                        return false
                    }
                    if alreadyDone { continuation.resume() }
                }
            }
            group.addTask {
                try? await Task.sleep(for: .milliseconds(Int(timeoutSeconds * 1000)))
                self.finishGathering()
            }
            await group.next()
            group.cancelAll()
        }
    }

    // MARK: - RTCPeerConnectionDelegate

    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCPeerConnectionState) {
        if newState == .connected {
            lock.withLock { _isConnected = true }
        }
    }

    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCIceGatheringState) {
        if newState == .complete {
            finishGathering()
        }
    }

    func peerConnection(_ peerConnection: RTCPeerConnection, didAdd rtpReceiver: RTCRtpReceiver, streams mediaStreams: [RTCMediaStream]) {
        if let videoTrack = rtpReceiver.track as? RTCVideoTrack {
            lock.withLock {
                _remoteVideoTrack = videoTrack
            }
            videoTrack.add(videoCollector)
        }
    }

    func peerConnection(_ peerConnection: RTCPeerConnection, didChange stateChanged: RTCSignalingState) {}
    func peerConnection(_ peerConnection: RTCPeerConnection, didAdd stream: RTCMediaStream) {}
    func peerConnection(_ peerConnection: RTCPeerConnection, didRemove stream: RTCMediaStream) {}
    func peerConnectionShouldNegotiate(_ peerConnection: RTCPeerConnection) {}
    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCIceConnectionState) {}
    func peerConnection(_ peerConnection: RTCPeerConnection, didGenerate candidate: RTCIceCandidate) {
        // As soon as we have a 127.0.0.1 UDP candidate, we can proceed quickly without waiting for non-loopback timeouts.
        if candidate.sdp.contains(" 127.0.0.1 ") && candidate.sdp.lowercased().contains(" udp ") {
            finishGathering()
        }
    }
    func peerConnection(_ peerConnection: RTCPeerConnection, didRemove candidates: [RTCIceCandidate]) {}
    func peerConnection(_ peerConnection: RTCPeerConnection, didOpen dataChannel: RTCDataChannel) {}

    // MARK: - RTCDataChannelDelegate

    func dataChannelDidChangeState(_ dataChannel: RTCDataChannel) {
        if dataChannel.readyState == .open {
            lock.withLock { _isDataChannelOpen = true }
        }
    }

    func dataChannel(_ dataChannel: RTCDataChannel, didReceiveMessageWith buffer: RTCDataBuffer) {
        guard !buffer.isBinary, let text = String(data: buffer.data, encoding: .utf8) else { return }
        lock.withLock {
            _receivedMessages.append(text)
        }
    }
}
