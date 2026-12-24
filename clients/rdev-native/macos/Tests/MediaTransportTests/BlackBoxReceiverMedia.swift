import AudioToolbox
import CoreMedia
import CoreVideo
import Foundation
import RTCAudioDeviceSupport
import VideoToolbox
import WebRTC

/// Silent headless ADM for the black-box receiver peer so Opus audio is actually decoded
/// and counted in WebRTC inbound-rtp stats without touching CoreAudio hardware.
/// Also analyzes decoded playout PCM (RMS energy + Goertzel tone detection at 440/660/1000 Hz)
/// so tests can verify real non-silent audio rather than decoded silence.
final class SilentReceiverAudioDevice: NSObject, RTCAudioDevice {
    struct PlayoutAnalysis {
        let windowFrames: Int
        let rmsLeft: Double
        let rmsRight: Double
        let goertzelLeft440: Double
        let goertzelLeft660: Double
        let goertzelLeft1000: Double
        let goertzelRight440: Double
        let goertzelRight660: Double
        let goertzelRight1000: Double

        var isStereoSeparated: Bool {
            goertzelLeft440 > goertzelLeft660 * 2.0 && goertzelRight660 > goertzelRight440 * 2.0
        }

        var hasValidTone: Bool {
            windowFrames >= 4800 &&
            rmsLeft > 0.03 &&
            rmsRight > 0.03 &&
            goertzelLeft440 > max(0.02, goertzelLeft1000 * 5.0) &&
            goertzelRight660 > max(0.02, goertzelRight1000 * 5.0)
        }
    }

    let deviceInputSampleRate = 48_000.0
    let deviceOutputSampleRate = 48_000.0
    let inputNumberOfChannels = 2
    let outputNumberOfChannels = 2
    let inputIOBufferDuration = 0.01
    let outputIOBufferDuration = 0.01
    let inputLatency = 0.0
    let outputLatency = 0.0

    private let lock = NSLock()
    private let analysisLock = NSLock()
    private var delegate: RTCAudioDeviceDelegate?
    private var playoutTimer: DispatchSourceTimer?
    private let timerQueue = DispatchQueue(label: "MediaTransportTests.SilentAudioPlayout")
    private var _isPlaying = false

    /// Rolling 200 ms window (9,600 frames at 48 kHz) of the LATEST playout samples, including silence.
    private let maxWindowFrames = 9_600
    private var _leftRing: [Double] = [Double](repeating: 0, count: 9_600)
    private var _rightRing: [Double] = [Double](repeating: 0, count: 9_600)
    private var _ringWriteIndex: Int = 0
    private var _ringFilled: Int = 0

    func resetPlayoutAnalysis() {
        analysisLock.withLock {
            _ringWriteIndex = 0
            _ringFilled = 0
        }
    }

    func playoutAnalysis() -> PlayoutAnalysis {
        let (leftWin, rightWin): ([Double], [Double]) = analysisLock.withLock {
            let count = _ringFilled
            guard count > 0 else { return ([], []) }
            var left = [Double]()
            var right = [Double]()
            left.reserveCapacity(count)
            right.reserveCapacity(count)
            let start = (_ringWriteIndex - count + maxWindowFrames) % maxWindowFrames
            for i in 0..<count {
                let idx = (start + i) % maxWindowFrames
                left.append(_leftRing[idx])
                right.append(_rightRing[idx])
            }
            return (left, right)
        }
        let n = leftWin.count
        var sumSqL = 0.0
        var sumSqR = 0.0
        for i in 0..<n {
            sumSqL += leftWin[i] * leftWin[i]
            sumSqR += rightWin[i] * rightWin[i]
        }
        let rmsL = n > 0 ? sqrt(sumSqL / Double(n)) : 0
        let rmsR = n > 0 ? sqrt(sumSqR / Double(n)) : 0
        return PlayoutAnalysis(
            windowFrames: n,
            rmsLeft: rmsL,
            rmsRight: rmsR,
            goertzelLeft440: Self.goertzelMagnitude(samples: leftWin, frequency: 440.0, sampleRate: deviceOutputSampleRate),
            goertzelLeft660: Self.goertzelMagnitude(samples: leftWin, frequency: 660.0, sampleRate: deviceOutputSampleRate),
            goertzelLeft1000: Self.goertzelMagnitude(samples: leftWin, frequency: 1000.0, sampleRate: deviceOutputSampleRate),
            goertzelRight440: Self.goertzelMagnitude(samples: rightWin, frequency: 440.0, sampleRate: deviceOutputSampleRate),
            goertzelRight660: Self.goertzelMagnitude(samples: rightWin, frequency: 660.0, sampleRate: deviceOutputSampleRate),
            goertzelRight1000: Self.goertzelMagnitude(samples: rightWin, frequency: 1000.0, sampleRate: deviceOutputSampleRate)
        )
    }

    private func inspectPlayoutPCM(_ scratch: [Int16], frames: Int) {
        guard frames > 0, scratch.count >= frames * 2 else { return }
        let scale = 1.0 / 32768.0
        analysisLock.withLock {
            for i in 0..<frames {
                _leftRing[_ringWriteIndex] = Double(scratch[i * 2]) * scale
                _rightRing[_ringWriteIndex] = Double(scratch[i * 2 + 1]) * scale
                _ringWriteIndex = (_ringWriteIndex + 1) % maxWindowFrames
            }
            _ringFilled = min(maxWindowFrames, _ringFilled + frames)
        }
    }

    private static func goertzelMagnitude(samples: [Double], frequency: Double, sampleRate: Double) -> Double {
        let n = samples.count
        guard n >= 256 else { return 0 }
        let omega = 2.0 * Double.pi * frequency / sampleRate
        let coeff = 2.0 * cos(omega)
        let invNm1 = 1.0 / Double(n - 1)
        var s1 = 0.0
        var s2 = 0.0
        for i in 0..<n {
            // Hann window suppresses spectral leakage into reference bins (e.g. 1000 Hz).
            let w = 0.5 * (1.0 - cos(2.0 * Double.pi * Double(i) * invNm1))
            let s0 = samples[i] * w + coeff * s1 - s2
            s2 = s1
            s1 = s0
        }
        let power = s1 * s1 + s2 * s2 - coeff * s1 * s2
        return sqrt(max(0.0, power)) / Double(n)
    }

    var isInitialized: Bool { lock.withLock { delegate != nil } }
    var isPlayoutInitialized: Bool { isInitialized }
    var isRecordingInitialized: Bool { isInitialized }
    var isPlaying: Bool { lock.withLock { _isPlaying } }
    var isRecording: Bool { false }

    func initialize(with delegate: RTCAudioDeviceDelegate) -> Bool {
        lock.withLock { self.delegate = delegate }
        return true
    }

    func terminateDevice() -> Bool {
        _ = stopPlayout()
        lock.withLock { delegate = nil }
        return true
    }

    func initializePlayout() -> Bool { isInitialized }
    func initializeRecording() -> Bool { isInitialized }

    func startPlayout() -> Bool {
        let activeDelegate = lock.withLock { () -> RTCAudioDeviceDelegate? in
            guard let delegate else { return nil }
            _isPlaying = true
            return delegate
        }
        guard let activeDelegate else { return false }
        let timer = DispatchSource.makeTimerSource(queue: timerQueue)
        timer.schedule(deadline: .now() + .milliseconds(10), repeating: .milliseconds(10))
        timer.setEventHandler { [weak self] in
            guard let self, self.isPlaying else { return }
            activeDelegate.dispatchAsync { [weak self] in
                guard let self, self.isPlaying else { return }
                var flags = AudioUnitRenderActionFlags()
                var stamp = AudioTimeStamp()
                stamp.mHostTime = CMClockConvertHostTimeToSystemUnits(CMClockGetTime(CMClockGetHostTimeClock()))
                stamp.mFlags = .hostTimeValid
                let frames: UInt32 = 480
                var scratch = [Int16](repeating: 0, count: Int(frames) * 2)
                let status: OSStatus = scratch.withUnsafeMutableBytes { raw in
                    var abl = AudioBufferList(
                        mNumberBuffers: 1,
                        mBuffers: AudioBuffer(
                            mNumberChannels: 2,
                            mDataByteSize: UInt32(raw.count),
                            mData: raw.baseAddress
                        )
                    )
                    return activeDelegate.getPlayoutData(&flags, &stamp, 0, frames, &abl)
                }
                if status == noErr {
                    self.inspectPlayoutPCM(scratch, frames: Int(frames))
                }
            }
        }
        lock.withLock {
            playoutTimer?.cancel()
            playoutTimer = timer
        }
        timer.resume()
        return true
    }

    func stopPlayout() -> Bool {
        let timer = lock.withLock { () -> DispatchSourceTimer? in
            _isPlaying = false
            let t = playoutTimer
            playoutTimer = nil
            return t
        }
        timer?.cancel()
        return true
    }

    func startRecording() -> Bool { true }
    func stopRecording() -> Bool { true }
}

/// Real VideoToolbox HEVC decoder for the black-box receiver peer so HEVC streams are
/// genuinely negotiated and hardware-decoded end-to-end.
final class VideoToolboxHEVCDecoder: NSObject, RTCVideoDecoder {
    private var callback: RTCVideoDecoderCallback?
    private var formatDescription: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var vps: Data?
    private var sps: Data?
    private var pps: Data?

    func setCallback(_ callback: @escaping RTCVideoDecoderCallback) {
        self.callback = callback
    }

    func startDecode(withNumberOfCores numberOfCores: Int32) -> Int {
        0
    }

    func release() -> Int {
        if let session {
            VTDecompressionSessionWaitForAsynchronousFrames(session)
            VTDecompressionSessionInvalidate(session)
        }
        session = nil
        formatDescription = nil
        vps = nil
        sps = nil
        pps = nil
        return 0
    }

    func implementationName() -> String {
        "VideoToolbox HEVC Decoder"
    }

    func decode(_ encodedImage: RTCEncodedImage, missingFrames: Bool, codecSpecificInfo info: RTCCodecSpecificInfo?, renderTimeMs: Int64) -> Int {
        let nalUnits = Self.splitAnnexB(encodedImage.buffer)
        guard !nalUnits.isEmpty else { return 0 }

        var paramSetsChanged = false
        var vclUnits: [Data] = []
        for nal in nalUnits {
            guard !nal.isEmpty else { continue }
            let nalType = (nal[0] >> 1) & 0x3F
            switch nalType {
            case 32: // VPS
                if vps != nal { vps = nal; paramSetsChanged = true }
            case 33: // SPS
                if sps != nal { sps = nal; paramSetsChanged = true }
            case 34: // PPS
                if pps != nal { pps = nal; paramSetsChanged = true }
            case 39, 40: // SEI
                continue
            default:
                vclUnits.append(nal)
            }
        }

        if paramSetsChanged || session == nil {
            guard let vps, let sps, let pps else { return 0 }
            if !configureSession(vps: vps, sps: sps, pps: pps) {
                return -1
            }
        }

        guard let session, let formatDescription, !vclUnits.isEmpty else { return 0 }

        var hvcc = Data()
        for nal in vclUnits {
            var lenBE = UInt32(nal.count).bigEndian
            withUnsafeBytes(of: &lenBE) { hvcc.append(contentsOf: $0) }
            hvcc.append(nal)
        }

        var blockBuffer: CMBlockBuffer?
        let totalLen = hvcc.count
        guard CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault,
            memoryBlock: nil,
            blockLength: totalLen,
            blockAllocator: kCFAllocatorDefault,
            customBlockSource: nil,
            offsetToData: 0,
            dataLength: totalLen,
            flags: 0,
            blockBufferOut: &blockBuffer
        ) == kCMBlockBufferNoErr, let blockBuffer else { return -1 }

        let copyStatus = hvcc.withUnsafeBytes { raw in
            CMBlockBufferReplaceDataBytes(with: raw.baseAddress!, blockBuffer: blockBuffer, offsetIntoDestination: 0, dataLength: totalLen)
        }
        guard copyStatus == kCMBlockBufferNoErr else { return -1 }

        var sampleBuffer: CMSampleBuffer?
        var sampleSize = totalLen
        var timing = CMSampleTimingInfo(
            duration: .invalid,
            presentationTimeStamp: CMTime(value: Int64(encodedImage.timeStamp), timescale: 90_000),
            decodeTimeStamp: .invalid
        )
        guard CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault,
            dataBuffer: blockBuffer,
            formatDescription: formatDescription,
            sampleCount: 1,
            sampleTimingEntryCount: 1,
            sampleTimingArray: &timing,
            sampleSizeEntryCount: 1,
            sampleSizeArray: &sampleSize,
            sampleBufferOut: &sampleBuffer
        ) == noErr, let sampleBuffer else { return -1 }

        let rtpTimestamp = Int32(bitPattern: encodedImage.timeStamp)
        let timestampNs = Int64(encodedImage.timeStamp) * 1_000_000 / 90
        let cb = callback
        var flagsOut = VTDecodeInfoFlags()
        let status = VTDecompressionSessionDecodeFrame(
            session,
            sampleBuffer: sampleBuffer,
            flags: [],
            infoFlagsOut: &flagsOut
        ) { status, _, imageBuffer, _, _ in
            guard status == noErr, let imageBuffer, let cb else {
                if status != noErr {
                    NSLog("VideoToolboxHEVCDecoder callback error: %d", status)
                }
                return
            }
            let frame = RTCVideoFrame(
                buffer: RTCCVPixelBuffer(pixelBuffer: imageBuffer),
                rotation: ._0,
                timeStampNs: timestampNs
            )
            frame.timeStamp = rtpTimestamp
            cb(frame)
        }
        if status != noErr {
            NSLog("VideoToolboxHEVCDecoder decode error: %d", status)
        }
        return status == noErr ? 0 : -1
    }

    private func configureSession(vps: Data, sps: Data, pps: Data) -> Bool {
        if let old = session {
            VTDecompressionSessionInvalidate(old)
            session = nil
        }
        var formatDesc: CMVideoFormatDescription?
        let status: OSStatus = vps.withUnsafeBytes { vPtr in
            sps.withUnsafeBytes { sPtr in
                pps.withUnsafeBytes { pPtr in
                    let pointers: [UnsafePointer<UInt8>] = [
                        vPtr.baseAddress!.assumingMemoryBound(to: UInt8.self),
                        sPtr.baseAddress!.assumingMemoryBound(to: UInt8.self),
                        pPtr.baseAddress!.assumingMemoryBound(to: UInt8.self)
                    ]
                    let sizes: [Int] = [vps.count, sps.count, pps.count]
                    return CMVideoFormatDescriptionCreateFromHEVCParameterSets(
                        allocator: kCFAllocatorDefault,
                        parameterSetCount: 3,
                        parameterSetPointers: pointers,
                        parameterSetSizes: sizes,
                        nalUnitHeaderLength: 4,
                        extensions: nil,
                        formatDescriptionOut: &formatDesc
                    )
                }
            }
        }
        guard status == noErr, let formatDesc else { return false }
        let destAttrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        ]
        var newSession: VTDecompressionSession?
        let createStatus = VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            formatDescription: formatDesc,
            decoderSpecification: nil,
            imageBufferAttributes: destAttrs as CFDictionary,
            outputCallback: nil,
            decompressionSessionOut: &newSession
        )
        guard createStatus == noErr, let newSession else { return false }
        _ = VTSessionSetProperty(newSession, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        self.formatDescription = formatDesc
        self.session = newSession
        return true
    }

    private static func splitAnnexB(_ data: Data) -> [Data] {
        let bytes = [UInt8](data)
        let n = bytes.count
        var starts: [(offset: Int, prefixLen: Int)] = []
        var i = 0
        while i + 2 < n {
            if bytes[i] == 0 && bytes[i + 1] == 0 {
                if bytes[i + 2] == 1 {
                    starts.append((i, 3))
                    i += 3
                    continue
                } else if i + 3 < n && bytes[i + 2] == 0 && bytes[i + 3] == 1 {
                    starts.append((i, 4))
                    i += 4
                    continue
                }
            }
            i += 1
        }
        guard !starts.isEmpty else { return [] }
        var units: [Data] = []
        for idx in 0..<starts.count {
            let start = starts[idx].offset + starts[idx].prefixLen
            let end = idx + 1 < starts.count ? starts[idx + 1].offset : n
            if end > start {
                units.append(Data(bytes[start..<end]))
            }
        }
        return units
    }
}

final class ReceiverVideoDecoderFactory: NSObject, RTCVideoDecoderFactory {
    private let base = RTCDefaultVideoDecoderFactory()

    func createDecoder(_ info: RTCVideoCodecInfo) -> RTCVideoDecoder? {
        if info.name.uppercased() == "H265" {
            return VideoToolboxHEVCDecoder()
        }
        return base.createDecoder(info)
    }

    func supportedCodecs() -> [RTCVideoCodecInfo] {
        var codecs = base.supportedCodecs()
        let highProfile = RTCVideoCodecInfo(name: "H264", parameters: [
            "profile-level-id": "640034",
            "packetization-mode": "1",
            "level-asymmetry-allowed": "1"
        ])
        if !codecs.contains(where: {
            $0.name.uppercased() == "H264" &&
            $0.parameters["profile-level-id"]?.lowercased() == "640034" &&
            $0.parameters["packetization-mode"] == "1"
        }) {
            codecs.insert(highProfile, at: 0)
        }
        if !codecs.contains(where: { $0.name.uppercased() == "H265" }) {
            codecs.append(RTCVideoCodecInfo(name: "H265", parameters: [
                "profile-id": "1",
                "level-id": "156",
                "tier-flag": "0",
                "tx-mode": "SRST"
            ]))
        }
        return codecs
    }
}

final class VideoFrameCollector: NSObject, RTCVideoRenderer {
    struct Snapshot {
        let count: Int
        let distinctMatchedCount: Int
        let width: Int32
        let height: Int32
        let sustainedDistinctFps: Double
        let latencyP50Ms: Double
        let latencyP95Ms: Double
        let latencySampleCount: Int
    }

    private let lock = NSLock()
    private var _count: Int = 0
    private var _lastWidth: Int32 = 0
    private var _lastHeight: Int32 = 0
    private var _firstFrameNs: UInt64?
    private var _lastFrameNs: UInt64?
    private var _matchedFrameTimestampsNs: [UInt64] = []
    private var _captureTimesNs: [UInt16: UInt64] = [:]
    private var _latenciesMs: [Double] = []

    func recordCaptureTime(frameID: UInt16, uptimeNs: UInt64) {
        lock.withLock {
            _captureTimesNs[frameID] = uptimeNs
        }
    }

    func setSize(_ size: CGSize) {}

    func renderFrame(_ frame: RTCVideoFrame?) {
        guard let frame else { return }
        let now = DispatchTime.now().uptimeNanoseconds
        let decodedID = Self.extractOpticalFrameID(from: frame)
        lock.withLock {
            _count += 1
            _lastWidth = frame.width
            _lastHeight = frame.height
            if _firstFrameNs == nil { _firstFrameNs = now }
            _lastFrameNs = now
            if let fid = decodedID, let captureNs = _captureTimesNs.removeValue(forKey: fid), now >= captureNs {
                let latMs = Double(now - captureNs) / 1e6
                if latMs >= 0 && latMs < 10_000 {
                    _latenciesMs.append(latMs)
                    _matchedFrameTimestampsNs.append(now)
                }
            }
        }
    }

    func snapshot() -> Snapshot {
        lock.withLock {
            let slice = _matchedFrameTimestampsNs.count >= 15
                ? _matchedFrameTimestampsNs.dropFirst(5)
                : _matchedFrameTimestampsNs[...]
            var sustainedDistinctFps = 0.0
            if slice.count >= 2, let first = slice.first, let last = slice.last {
                let windowStart = _matchedFrameTimestampsNs.count >= 15 ? first : min(_firstFrameNs ?? first, first)
                let windowEnd = max(_lastFrameNs ?? last, last)
                if windowEnd > windowStart {
                    sustainedDistinctFps = Double(slice.count - 1) / (Double(windowEnd - windowStart) / 1e9)
                }
            }
            let sortedLat = _latenciesMs.sorted()
            return Snapshot(
                count: _count,
                distinctMatchedCount: _matchedFrameTimestampsNs.count,
                width: _lastWidth,
                height: _lastHeight,
                sustainedDistinctFps: sustainedDistinctFps,
                latencyP50Ms: Self.percentile(sortedLat, 0.50),
                latencyP95Ms: Self.percentile(sortedLat, 0.95),
                latencySampleCount: sortedLat.count
            )
        }
    }

    private static func percentile(_ sorted: [Double], _ p: Double) -> Double {
        guard !sorted.isEmpty else { return 0 }
        let idx = min(sorted.count - 1, max(0, Int((Double(sorted.count - 1) * p).rounded())))
        return sorted[idx]
    }

    /// Reads the 32-bit optical frame tag stamped into rows 0..<16 (32 blocks of 16x16 luma)
    /// and verifies `upper16 == ~lower16` to eliminate false matches.
    private static func extractOpticalFrameID(from frame: RTCVideoFrame) -> UInt16? {
        guard frame.width >= 512, frame.height >= 16 else { return nil }
        if let cvBuf = frame.buffer as? RTCCVPixelBuffer {
            let pb = cvBuf.pixelBuffer
            CVPixelBufferLockBaseAddress(pb, .readOnly)
            defer { CVPixelBufferUnlockBaseAddress(pb, .readOnly) }
            guard let yBase = CVPixelBufferGetBaseAddressOfPlane(pb, 0)?.assumingMemoryBound(to: UInt8.self) else {
                return nil
            }
            let stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0)
            return decodeTag(yBase: yBase, stride: stride)
        }
        let i420 = frame.buffer.toI420()
        return decodeTag(yBase: i420.dataY, stride: Int(i420.strideY))
    }

    private static func decodeTag(yBase: UnsafePointer<UInt8>, stride: Int) -> UInt16? {
        var tag: UInt32 = 0
        for bit in 0..<32 {
            // Average a 4x4 patch at the center of each 16x16 block for codec-noise immunity.
            let x0 = bit * 16 + 6
            var sum = 0
            for r in 6..<10 {
                let row = yBase + r * stride + x0
                sum += Int(row[0]) + Int(row[1]) + Int(row[2]) + Int(row[3])
            }
            let avg = sum >> 4
            tag = (tag << 1) | (avg >= 128 ? 1 : 0)
        }
        let hi = UInt16(truncatingIfNeeded: tag >> 16)
        let lo = UInt16(truncatingIfNeeded: tag & 0xFFFF)
        guard hi == ~lo else { return nil }
        return hi
    }
}
