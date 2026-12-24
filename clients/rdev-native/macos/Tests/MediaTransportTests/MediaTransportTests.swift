import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox
import XCTest
@testable import TailRemote

final class MediaTransportTests: XCTestCase {
    static var backend: TailRTCBackend?
    private static var scorecardLines: [String] = []

    override class func setUp() {
        super.setUp()
        // Use synthetic audio mode so black-box tests do not require ScreenCaptureKit permissions.
        backend = TailRTCBackend(useSystemAudioCapture: false)
        scorecardLines = []
    }

    override func setUpWithError() throws {
        try super.setUpWithError()
        _ = try XCTUnwrap(Self.backend, "Media backend was not initialized")
    }

    override class func tearDown() {
        let header = """
        ================================================================================
        TailRemote Media Transport Scorecard (Backend: tailrtc)
        ================================================================================
        """
        print("\n" + header)
        for line in scorecardLines {
            print(line)
        }
        print("================================================================================\n")
        super.tearDown()
    }

    func recordScore(_ line: String) {
        Self.scorecardLines.append(line)
    }

    // MARK: - Helpers

    struct Harness {
        let session: TailRTCSession
        let receiver: BlackBoxReceiverPeer
        let proxy: UDPImpairmentProxy
        let senderReceivedMessages: LockedArray<String>
        let senderConnected: LockedFlag
        let senderDataChannelOpened: LockedFlag

        @MainActor
        func close() {
            session.close()
            receiver.close()
            proxy.stop()
        }
    }

    final class LockedFlag: @unchecked Sendable {
        private let lock = NSLock()
        private var value = false
        func set() { lock.withLock { value = true } }
        func get() -> Bool { lock.withLock { value } }
        func take() -> Bool {
            lock.withLock {
                let prev = value
                value = false
                return prev
            }
        }
    }

    final class LockedArray<Element>: @unchecked Sendable {
        private let lock = NSLock()
        private var items: [Element] = []
        func append(_ item: Element) { lock.withLock { items.append(item) } }
        func snapshot() -> [Element] { lock.withLock { items } }
    }

    @MainActor
    func makeConnectedHarness(
        codec: String = "H264",
        audio: Bool = false,
        fps: Int = 30,
        maxBitrateMbps: Int = 25,
        profile: UDPImpairmentProxy.Profile = .cleanLAN,
        seed: UInt64 = 0x5441494C_52454D4F
    ) async throws -> Harness {
        let proxy = try UDPImpairmentProxy(profile: profile, seed: seed)
        let receiver = BlackBoxReceiverPeer()
        let activeBackend = try XCTUnwrap(Self.backend)
        let session = try activeBackend.makeSession()

        let senderConnected = LockedFlag()
        let senderDataChannelOpened = LockedFlag()
        let senderMessages = LockedArray<String>()

        session.onConnected = {
            senderConnected.set()
        }
        session.onDataChannelOpen = { _ in
            senderDataChannelOpened.set()
        }
        session.onDataChannelMessage = { data in
            if let text = String(data: data, encoding: .utf8) {
                senderMessages.append(text)
            }
        }

        let rawOffer = try await receiver.createInitialOffer(preferredCodec: codec, audio: audio)
        let proxiedOffer = proxy.rewriteOfferForSender(rawOffer)
        let options = MediaTransportOfferOptions(
            sdp: proxiedOffer,
            fps: fps,
            maxBitrateMbps: maxBitrateMbps,
            codec: codec,
            preferredCodec: codec,
            audio: audio,
            hostIPs: ["127.0.0.1"],
            direct: true
        )
        var negotiatedLimits: CaptureLimits?
        var negotiatedBeforeConnected = false
        let answer = try await session.negotiateOffer(options) { limits in
            negotiatedLimits = limits
            negotiatedBeforeConnected = !senderConnected.get()
        }
        let limits = try XCTUnwrap(negotiatedLimits, "onNegotiated callback was not invoked")
        XCTAssertTrue(negotiatedBeforeConnected, "onNegotiated must be invoked before onConnected")
        XCTAssertGreaterThan(limits.blockSize, 0, "Expected valid CaptureLimits.blockSize > 0")
        XCTAssertGreaterThan(limits.maxBlocksPerFrame, 0, "Expected valid CaptureLimits.maxBlocksPerFrame > 0")
        XCTAssertGreaterThan(limits.maxBlocksPerSecond, 0, "Expected valid CaptureLimits.maxBlocksPerSecond > 0")
        XCTAssertEqual(limits.blockSize, answer.captureLimits.blockSize)
        XCTAssertEqual(limits.maxBlocksPerFrame, answer.captureLimits.maxBlocksPerFrame)
        XCTAssertEqual(limits.maxBlocksPerSecond, answer.captureLimits.maxBlocksPerSecond)

        let proxiedAnswer = proxy.rewriteAnswerForReceiver(answer.sdp)
        try await receiver.applyAnswer(proxiedAnswer)

        let receiverReady = await receiver.waitUntilConnected(timeoutSeconds: 5.0)
        XCTAssertTrue(receiverReady, "Receiver peer failed to connect within 5s")
        let senderReady = await waitUntil(timeoutSeconds: 5.0) { senderConnected.get() }
        XCTAssertTrue(senderReady, "Sender session failed to connect within 5s")

        return Harness(
            session: session,
            receiver: receiver,
            proxy: proxy,
            senderReceivedMessages: senderMessages,
            senderConnected: senderConnected,
            senderDataChannelOpened: senderDataChannelOpened
        )
    }

    func startVideoFeed(
        session: TailRTCSession,
        width: Int = 1280,
        height: Int = 720,
        fps: Int = 30,
        highEntropy: Bool = false,
        keyframeTrigger: LockedFlag? = nil,
        onBeforeForceKeyFrame: (@Sendable () async -> Void)? = nil,
        collector: VideoFrameCollector? = nil
    ) -> Task<Void, Never> {
        let generator = SyntheticVideoGenerator(width: width, height: height)
        let intervalNs = UInt64(1_000_000_000 / max(1, fps))
        return Task.detached(priority: .userInitiated) {
            var nextTick = DispatchTime.now().uptimeNanoseconds
            var frameNo = 0
            while !Task.isCancelled {
                let triggeredKF = keyframeTrigger?.take() == true
                if triggeredKF {
                    await onBeforeForceKeyFrame?()
                    nextTick = DispatchTime.now().uptimeNanoseconds
                }
                if let tagged = generator.nextTaggedFrame(highEntropy: highEntropy) {
                    let captureUptimeNs = DispatchTime.now().uptimeNanoseconds
                    collector?.recordCaptureTime(frameID: tagged.frameID, uptimeNs: captureUptimeNs)
                    let nowNs = CMTimeConvertScale(
                        CMClockGetTime(CMClockGetHostTimeClock()),
                        timescale: 1_000_000_000,
                        method: .default
                    ).value
                    let forceKF = frameNo == 0 || triggeredKF
                    session.pushVideoFrame(tagged.pixelBuffer, timestampNs: nowNs, forceKeyFrame: forceKF)
                    frameNo += 1
                }
                nextTick &+= intervalNs
                let now = DispatchTime.now().uptimeNanoseconds
                if nextTick > now {
                    try? await Task.sleep(nanoseconds: nextTick - now)
                } else {
                    nextTick = now
                }
            }
        }
    }

    func startAudioFeed(session: TailRTCSession) -> Task<Void, Never> {
        let generator = SyntheticAudioGenerator()
        let intervalNs: UInt64 = 10_000_000 // 10 ms
        return Task.detached(priority: .userInitiated) {
            var pcm = [Int16](repeating: 0, count: generator.framesPerChunk * 2)
            var nextTick = DispatchTime.now().uptimeNanoseconds
            while !Task.isCancelled {
                generator.fill10msChunk(into: &pcm)
                let hostTime = CMClockConvertHostTimeToSystemUnits(CMClockGetTime(CMClockGetHostTimeClock()))
                pcm.withUnsafeBufferPointer { buf in
                    session.pushAudioPCM(buf, hostTime: hostTime)
                }
                nextTick &+= intervalNs
                let now = DispatchTime.now().uptimeNanoseconds
                if nextTick > now {
                    try? await Task.sleep(nanoseconds: nextTick - now)
                } else {
                    nextTick = now
                }
            }
        }
    }

    // MARK: - Test 1: H.264 Clean Connect & Frame Decode

    @MainActor
    func test01_H264CleanConnectAndFrameDecode() async throws {
        let harness = try await makeConnectedHarness(codec: "H264", audio: false, fps: 30, profile: .cleanLAN)
        let feed = startVideoFeed(
            session: harness.session,
            width: 1280,
            height: 720,
            fps: 30,
            collector: harness.receiver.videoCollector
        )
        defer {
            feed.cancel()
            harness.close()
        }

        let gotFrames = await harness.receiver.waitForDecodedFrames(atLeast: 45, timeoutSeconds: 4.0)
        XCTAssertTrue(gotFrames, "Expected >= 45 decoded H.264 frames")

        let collector = harness.receiver.videoCollector.snapshot()
        let inbound = await harness.receiver.readInboundStats()
        let outbound = await harness.session.stats(includeExtended: true)
        let encoderName = outbound["encoderImplementation"] as? String ?? "unknown"
        let framesEncoded = (outbound["framesEncoded"] as? NSNumber)?.intValue ?? 0

        feed.cancel()
        await feed.value
        harness.close()

        XCTAssertEqual(collector.width, 1280)
        XCTAssertEqual(collector.height, 720)
        XCTAssertGreaterThanOrEqual(collector.distinctMatchedCount, 40, "Expected >= 40 fresh distinct H.264 frames, got \(collector.distinctMatchedCount)")
        XCTAssertGreaterThanOrEqual(collector.sustainedDistinctFps, 20.0, "Expected sustained >= 20 distinct fps on 30 fps feed, got \(collector.sustainedDistinctFps)")
        XCTAssertGreaterThanOrEqual(collector.latencySampleCount, 20, "Expected >= 20 matched capture-to-render latency samples")
        XCTAssertGreaterThan(collector.latencyP50Ms, 0.0, "Expected positive capture-to-render latency")
        XCTAssertLessThan(collector.latencyP95Ms, 150.0, "Expected clean LAN p95 capture-to-render latency < 150 ms, got \(collector.latencyP95Ms)")
        XCTAssertGreaterThan(framesEncoded, 0)
        XCTAssertEqual(encoderName, "VideoToolbox Low Latency", "Expected TailRemote VideoToolbox Low Latency encoder, got \(encoderName)")
        XCTAssertTrue(inbound.videoCodecMime.lowercased().contains("h264"), "Expected H264 codec, got \(inbound.videoCodecMime)")

        recordScore(String(
            format: "[1] H.264 Clean LAN      | %dx%d | decoded=%d (%.1f distinct fps) | lat=%.1f/%.1fms (n=%d) | encoded=%d | encoder=%@ | codec=%@",
            collector.width, collector.height, collector.count, collector.sustainedDistinctFps,
            collector.latencyP50Ms, collector.latencyP95Ms, collector.latencySampleCount,
            framesEncoded, encoderName, inbound.videoCodecMime
        ))
    }

    // MARK: - Test 2: HEVC Connect & Frame Decode

    @MainActor
    func test02_HEVCConnectAndFrameDecode() async throws {
        guard VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC) else {
            throw XCTSkip("Hardware HEVC VideoToolbox support not available on this host")
        }

        let harness = try await makeConnectedHarness(codec: "H265", audio: false, fps: 30, profile: .cleanLAN)
        // Use high-entropy synthetic frames for multi-packet keyframes.
        let feed = startVideoFeed(
            session: harness.session,
            width: 1280,
            height: 720,
            fps: 30,
            highEntropy: true,
            collector: harness.receiver.videoCollector
        )
        defer {
            feed.cancel()
            harness.close()
        }

        let gotFrames = await harness.receiver.waitForDecodedFrames(atLeast: 30, timeoutSeconds: 4.0)
        XCTAssertTrue(gotFrames, "Expected >= 30 decoded HEVC frames")

        let collector = harness.receiver.videoCollector.snapshot()
        let inbound = await harness.receiver.readInboundStats()
        let outbound = await harness.session.stats(includeExtended: true)
        let encoderName = outbound["encoderImplementation"] as? String ?? "unknown"
        let framesEncoded = (outbound["framesEncoded"] as? NSNumber)?.intValue ?? 0

        feed.cancel()
        await feed.value
        harness.close()

        let decodeRatio = Double(collector.count) / Double(max(1, framesEncoded))
        XCTAssertEqual(collector.width, 1280)
        XCTAssertEqual(collector.height, 720)
        XCTAssertGreaterThanOrEqual(collector.distinctMatchedCount, 25, "Expected >= 25 fresh distinct HEVC frames, got \(collector.distinctMatchedCount)")
        XCTAssertGreaterThanOrEqual(collector.sustainedDistinctFps, 20.0, "HEVC decode stalled (expected >= 20 distinct fps, got \(collector.sustainedDistinctFps))")
        XCTAssertGreaterThanOrEqual(collector.latencySampleCount, 20, "Expected >= 20 matched HEVC capture-to-render latency samples")
        XCTAssertGreaterThan(collector.latencyP50Ms, 0.0, "Expected positive HEVC capture-to-render latency")
        XCTAssertLessThan(collector.latencyP95Ms, 150.0, "Expected clean LAN HEVC p95 capture-to-render latency < 150 ms, got \(collector.latencyP95Ms)")
        XCTAssertGreaterThan(framesEncoded, 0)
        XCTAssertGreaterThan(decodeRatio, 0.5, "HEVC decode/encode ratio too low (\(collector.count)/\(framesEncoded))")
        XCTAssertTrue(
            inbound.videoCodecMime.lowercased().contains("h265") || inbound.videoCodecMime.lowercased().contains("hevc"),
            "Expected H265/HEVC codec, got \(inbound.videoCodecMime)"
        )

        recordScore(String(
            format: "[2] HEVC Clean LAN       | %dx%d | decoded=%d (%.1f distinct fps) | lat=%.1f/%.1fms (n=%d) | encoded=%d | encoder=%@ | codec=%@",
            collector.width, collector.height, collector.count, collector.sustainedDistinctFps,
            collector.latencyP50Ms, collector.latencyP95Ms, collector.latencySampleCount,
            framesEncoded, encoderName, inbound.videoCodecMime
        ))
    }

    // MARK: - Test 3: DataChannel Bidirectional + 64 KiB Clipboard Payload

    @MainActor
    func test03_DataChannelBidirectionalAnd64KiBClipboard() async throws {
        let harness = try await makeConnectedHarness(codec: "H264", audio: false, fps: 30, profile: .cleanLAN)
        defer { harness.close() }

        let dcOpen = await harness.receiver.waitUntilDataChannelOpen(timeoutSeconds: 4.0)
        XCTAssertTrue(dcOpen, "Receiver input DataChannel did not open")
        let senderDCOpen = await waitUntil(timeoutSeconds: 4.0) { harness.senderDataChannelOpened.get() }
        XCTAssertTrue(senderDCOpen, "Sender did not receive input DataChannel")

        // Small bidirectional input messages
        let clientToHost = #"{"type":"mouse-move","x":512,"y":384}"#
        XCTAssertTrue(harness.receiver.sendDataChannelText(clientToHost))
        let hostReceived = await waitUntil(timeoutSeconds: 3.0) { harness.senderReceivedMessages.snapshot().contains(clientToHost) }
        XCTAssertTrue(hostReceived, "Host did not receive client input message")

        let hostToClient = #"{"type":"cursor-shape","cursor":"pointer"}"#
        XCTAssertTrue(harness.session.sendDataChannelText(hostToClient))
        let receivedSmall = await harness.receiver.waitForMessage(where: { $0 == hostToClient }, timeoutSeconds: 3.0)
        XCTAssertEqual(receivedSmall, hostToClient)

        // 64 KiB escaped JSON clipboard payload + ordering sentinel
        let rawBody = String(repeating: #"Line \"quoted\" \n TailRemote-Clip-0123456789ABCDEF "#, count: 1400)
        let clipboardDict: [String: Any] = ["type": "clipboard", "text": rawBody]
        let clipboardJSONData = try JSONSerialization.data(withJSONObject: clipboardDict)
        let clipboardPayload = String(decoding: clipboardJSONData, as: UTF8.self)
        XCTAssertGreaterThanOrEqual(clipboardPayload.utf8.count, 65_536, "Clipboard payload must be >= 64 KiB")

        let orderSentinel = #"{"type":"clipboard-sentinel","seq":999}"#
        let t0 = DispatchTime.now().uptimeNanoseconds
        XCTAssertTrue(harness.session.sendDataChannelText(clipboardPayload))
        XCTAssertTrue(harness.session.sendDataChannelText(orderSentinel))

        let receivedSentinel = await harness.receiver.waitForMessage(where: { $0 == orderSentinel }, timeoutSeconds: 5.0)
        let elapsedMs = Double(DispatchTime.now().uptimeNanoseconds - t0) / 1e6
        XCTAssertEqual(receivedSentinel, orderSentinel, "Order sentinel did not arrive")

        let allMsgs = harness.receiver.receivedMessages
        let clipIdx = try XCTUnwrap(allMsgs.firstIndex(of: clipboardPayload), "64 KiB clipboard payload was missing or corrupted")
        let sentIdx = try XCTUnwrap(allMsgs.firstIndex(of: orderSentinel), "Ordering sentinel was missing")
        XCTAssertLessThan(clipIdx, sentIdx, "64 KiB clipboard payload arrived out of order")

        recordScore(String(
            format: "[3] DataChannel + 64KiB  | bidir=OK | payload=%d bytes | ordered=OK | delivery=%.1f ms",
            clipboardPayload.utf8.count, elapsedMs
        ))
    }

    // MARK: - Test 4: Late Audio Enable Renegotiation

    @MainActor
    func test04_LateAudioEnableRenegotiation() async throws {
        let harness = try await makeConnectedHarness(codec: "H264", audio: false, fps: 30, profile: .cleanLAN)
        let videoFeed = startVideoFeed(session: harness.session, width: 1280, height: 720, fps: 30)
        var audioFeed: Task<Void, Never>?
        defer {
            audioFeed?.cancel()
            videoFeed.cancel()
            harness.close()
        }

        // First establish smooth video-only streaming
        let preVideo = await harness.receiver.waitForDecodedFrames(atLeast: 12, timeoutSeconds: 3.0)
        XCTAssertTrue(preVideo, "Video-only phase did not decode frames")
        let framesBeforeReneg = harness.receiver.videoCollector.snapshot().count
        XCTAssertFalse(harness.session.hasAudio)

        // Reset receiver playout tone analyzer before renegotiation
        BlackBoxReceiverPeer.sharedAudioDevice.resetPlayoutAnalysis()

        // Renegotiate to add recvonly Opus audio
        let rawAudioOffer = try await harness.receiver.createAudioRenegotiationOffer()
        let proxiedAudioOffer = harness.proxy.rewriteOfferForSender(rawAudioOffer)
        let maybeAudioAnswer = try await harness.session.renegotiateAudio(offerSDP: proxiedAudioOffer)
        let rawAudioAnswer = try XCTUnwrap(
            maybeAudioAnswer,
            "Expected non-nil audio renegotiation answer"
        )
        let proxiedAudioAnswer = harness.proxy.rewriteAnswerForReceiver(rawAudioAnswer)
        try await harness.receiver.applyAnswer(proxiedAudioAnswer)
        XCTAssertTrue(harness.session.hasAudio)

        // Start synthetic 48 kHz stereo PCM feed (440 Hz L / 660 Hz R)
        audioFeed = startAudioFeed(session: harness.session)

        // Wait for audio packets, decoded samples, AND verified non-silent 440/660 Hz playout tone
        let deadline = Date().addingTimeInterval(5.0)
        var inbound = ReceiverInboundStats()
        var playout = BlackBoxReceiverPeer.sharedAudioDevice.playoutAnalysis()
        while Date() < deadline {
            inbound = await harness.receiver.readInboundStats()
            playout = BlackBoxReceiverPeer.sharedAudioDevice.playoutAnalysis()
            let currentVideo = harness.receiver.videoCollector.snapshot().count
            if inbound.audioPacketsReceived >= 15 &&
               inbound.audioBytesReceived > 0 &&
               inbound.audioTotalSamplesReceived > 0 &&
               playout.hasValidTone &&
               currentVideo >= framesBeforeReneg + 12 {
                break
            }
            try? await Task.sleep(for: .milliseconds(50))
        }

        // Verify continuous decoded sample growth AND sustained tone over a later 300 ms playout window
        // (> 200 ms rolling window) so a brief tone burst followed by silence cannot pass.
        let samplesBeforeLaterWindow = inbound.audioTotalSamplesReceived
        try? await Task.sleep(for: .milliseconds(300))
        inbound = await harness.receiver.readInboundStats()
        playout = BlackBoxReceiverPeer.sharedAudioDevice.playoutAnalysis()

        let framesAfterReneg = harness.receiver.videoCollector.snapshot().count
        let outbound = await harness.session.stats(includeExtended: true)
        let audioPacketsSent = (outbound["audioPacketsSent"] as? NSNumber)?.intValue ?? 0

        audioFeed?.cancel()
        if let af = audioFeed { await af.value }
        videoFeed.cancel()
        await videoFeed.value
        harness.close()

        XCTAssertGreaterThanOrEqual(inbound.audioPacketsReceived, 15, "Receiver did not receive Opus audio packets after renegotiation")
        XCTAssertGreaterThan(inbound.audioBytesReceived, 0, "Receiver audioBytesReceived was 0")
        XCTAssertGreaterThanOrEqual(
            inbound.audioTotalSamplesReceived,
            samplesBeforeLaterWindow + 4800,
            "Expected decoded audio samples to grow by >= 4800 over later 300 ms window (\(samplesBeforeLaterWindow) -> \(inbound.audioTotalSamplesReceived))"
        )
        XCTAssertEqual(
            inbound.audioCodecMime.lowercased(),
            "audio/opus",
            "Expected negotiated audio codec MIME audio/opus, got \(inbound.audioCodecMime)"
        )
        XCTAssertTrue(
            playout.hasValidTone,
            String(
                format: "Receiver latest 200ms playout lacked valid 440/660 Hz tone (win=%d rmsL=%.3f rmsR=%.3f L440=%.4f L1k=%.4f R660=%.4f R1k=%.4f)",
                playout.windowFrames, playout.rmsLeft, playout.rmsRight,
                playout.goertzelLeft440, playout.goertzelLeft1000,
                playout.goertzelRight660, playout.goertzelRight1000
            )
        )
        XCTAssertTrue(
            playout.isStereoSeparated,
            String(
                format: "Expected stereo channel separation in playout (rmsL=%.3f rmsR=%.3f L440=%.4f R660=%.4f)",
                playout.rmsLeft, playout.rmsRight,
                playout.goertzelLeft440, playout.goertzelRight660
            )
        )
        XCTAssertGreaterThan(framesAfterReneg, framesBeforeReneg + 10, "Video stalled during/after late audio renegotiation")

        recordScore(String(
            format: "[4] Late Audio Renegot.  | audioRxPkts=%d (tx=%d, %d B, samples=%d, codec=%@) | rms=%.2f/%.2f tone=%@(440=%.3f,660=%.3f,1k=%.4f) | videoFrames=%d->%d",
            inbound.audioPacketsReceived, audioPacketsSent, inbound.audioBytesReceived, inbound.audioTotalSamplesReceived,
            inbound.audioCodecMime,
            playout.rmsLeft, playout.rmsRight, playout.isStereoSeparated ? "stereo" : "mono-mix",
            playout.goertzelLeft440, playout.goertzelRight660, max(playout.goertzelLeft1000, playout.goertzelRight1000),
            framesBeforeReneg, framesAfterReneg
        ))
    }

}
