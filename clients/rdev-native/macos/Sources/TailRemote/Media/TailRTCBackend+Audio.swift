import AudioToolbox
import CoreMedia
import CTailRTC
import Foundation
import ScreenCaptureKit

/// Self-contained zero-hot-alloc macOS AudioToolbox Opus encoder:
/// 48 kHz 2-ch Int16 interleaved PCM -> 48 kHz Opus (960 frames = 20 ms, 128 kbps).
final class AudioToolboxOpusEncoder {
    static let frameCountPerPacket = 960
    private static let channels = 2
    private static let kNoMoreAudioData: OSStatus = 0x6E6F6D6F // 'nomo'

    private var converter: AudioConverterRef?
    private var pcmAccum: [Int16]
    private var accumFrames: Int = 0
    private var outputBuf: [UInt8]

    private struct FillContext {
        var base: UnsafeMutablePointer<Int16>
        var totalFrames: Int
        var offset: Int
    }

    init?() {
        // Encode 2-channel stereo Opus (RFC 7587 opus/48000/2).
        self.pcmAccum = [Int16](repeating: 0, count: Self.frameCountPerPacket * Self.channels)
        self.outputBuf = []

        var inDesc = AudioStreamBasicDescription(
            mSampleRate: 48_000.0,
            mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
            mBytesPerPacket: UInt32(Self.channels * MemoryLayout<Int16>.size),
            mFramesPerPacket: 1,
            mBytesPerFrame: UInt32(Self.channels * MemoryLayout<Int16>.size),
            mChannelsPerFrame: UInt32(Self.channels),
            mBitsPerChannel: 16,
            mReserved: 0
        )
        var outDesc = AudioStreamBasicDescription(
            mSampleRate: 48_000.0,
            mFormatID: kAudioFormatOpus,
            mFormatFlags: 0,
            mBytesPerPacket: 0,
            mFramesPerPacket: UInt32(Self.frameCountPerPacket),
            mBytesPerFrame: 0,
            mChannelsPerFrame: UInt32(Self.channels),
            mBitsPerChannel: 0,
            mReserved: 0
        )

        var conv: AudioConverterRef?
        let status = AudioConverterNew(&inDesc, &outDesc, &conv)
        guard status == noErr, let conv else {
            return nil
        }

        var bitrate: UInt32 = 128_000
        var packetLimit = UInt32(TAILRTC_AUDIO_MAX_PAYLOAD) * 8
        var maximumPacketSize: UInt32 = 0
        var propertySize = UInt32(MemoryLayout<UInt32>.size)
        guard AudioConverterSetProperty(
            conv, kAudioCodecPropertyPacketSizeLimitForVBR, propertySize, &packetLimit
        ) == noErr,
        AudioConverterSetProperty(
            conv, kAudioConverterEncodeBitRate, propertySize, &bitrate
        ) == noErr,
        AudioConverterGetProperty(
            conv, kAudioConverterPropertyMaximumOutputPacketSize, &propertySize, &maximumPacketSize
        ) == noErr, maximumPacketSize > 0 else {
            AudioConverterDispose(conv)
            return nil
        }
        self.outputBuf = [UInt8](repeating: 0, count: Int(maximumPacketSize))
        self.converter = conv
    }

    deinit {
        if let converter {
            AudioConverterDispose(converter)
        }
    }

    func pushPCM(
        _ interleavedInt16: UnsafeBufferPointer<Int16>,
        onPacket: (UnsafePointer<UInt8>, Int) -> Void
    ) {
        guard let converter,
              let srcBase = interleavedInt16.baseAddress else { return }
        let totalInFrames = interleavedInt16.count / Self.channels
        guard totalInFrames > 0 else { return }

        var inFrameOffset = 0
        while inFrameOffset < totalInFrames {
            let needed = Self.frameCountPerPacket - accumFrames
            let copyFrames = min(needed, totalInFrames - inFrameOffset)
            pcmAccum.withUnsafeMutableBufferPointer { dst in
                let dstPtr = dst.baseAddress! + (accumFrames * Self.channels)
                let srcPtr = srcBase + (inFrameOffset * Self.channels)
                _ = memcpy(dstPtr, srcPtr, copyFrames * Self.channels * MemoryLayout<Int16>.size)
            }
            accumFrames += copyFrames
            inFrameOffset += copyFrames

            if accumFrames == Self.frameCountPerPacket {
                encodeAccumulatedFrame(converter: converter, onPacket: onPacket)
                accumFrames = 0
            }
        }
    }

    private func encodeAccumulatedFrame(
        converter: AudioConverterRef,
        onPacket: (UnsafePointer<UInt8>, Int) -> Void
    ) {
        var outPacketCount: UInt32 = 1
        var outPacketDesc = AudioStreamPacketDescription()
        let outCap = UInt32(outputBuf.count)

        let status: OSStatus = pcmAccum.withUnsafeMutableBufferPointer { pcmBuf in
            outputBuf.withUnsafeMutableBytes { outRaw in
                var ctx = FillContext(
                    base: pcmBuf.baseAddress!,
                    totalFrames: Self.frameCountPerPacket,
                    offset: 0
                )
                var outList = AudioBufferList(
                    mNumberBuffers: 1,
                    mBuffers: AudioBuffer(
                        mNumberChannels: UInt32(Self.channels),
                        mDataByteSize: outCap,
                        mData: outRaw.baseAddress!
                    )
                )
                return withUnsafeMutablePointer(to: &ctx) { ctxPtr in
                    AudioConverterFillComplexBuffer(
                        converter,
                        { _, ioNumberDataPackets, ioData, _, inUserData in
                            guard let inUserData else { return kAudio_ParamError }
                            let c = inUserData.assumingMemoryBound(to: FillContext.self)
                            let remaining = c.pointee.totalFrames - c.pointee.offset
                            if remaining <= 0 {
                                ioNumberDataPackets.pointee = 0
                                return AudioToolboxOpusEncoder.kNoMoreAudioData
                            }
                            let requested = Int(ioNumberDataPackets.pointee)
                            let toProvide = min(max(requested, 0), remaining)
                            if toProvide <= 0 {
                                ioNumberDataPackets.pointee = 0
                                return AudioToolboxOpusEncoder.kNoMoreAudioData
                            }
                            let sampleOffset = c.pointee.offset * AudioToolboxOpusEncoder.channels
                            let byteCount = UInt32(
                                toProvide * AudioToolboxOpusEncoder.channels * MemoryLayout<Int16>.size
                            )
                            ioNumberDataPackets.pointee = UInt32(toProvide)
                            ioData.pointee.mNumberBuffers = 1
                            ioData.pointee.mBuffers.mNumberChannels = UInt32(AudioToolboxOpusEncoder.channels)
                            ioData.pointee.mBuffers.mDataByteSize = byteCount
                            ioData.pointee.mBuffers.mData = UnsafeMutableRawPointer(c.pointee.base + sampleOffset)
                            c.pointee.offset += toProvide
                            return noErr
                        },
                        ctxPtr,
                        &outPacketCount,
                        &outList,
                        &outPacketDesc
                    )
                }
            }
        }

        guard (status == noErr || status == Self.kNoMoreAudioData), outPacketCount > 0 else { return }
        let encodedBytes = Int(outPacketDesc.mDataByteSize)
        guard encodedBytes > 0, encodedBytes <= Int(TAILRTC_AUDIO_MAX_PAYLOAD) else { return }
        outputBuf.withUnsafeBufferPointer { buf in
            if let base = buf.baseAddress {
                onPacket(base, encodedBytes)
            }
        }
    }
}

final class TailRTCSystemAudioOutput: NSObject, SCStreamOutput {
    let queue = DispatchQueue(label: "tailremote.tailrtc-system-audio", qos: .userInitiated)
    private let onPCM: (UnsafeBufferPointer<Int16>) -> Void
    private var scratch: [Int16] = [Int16](repeating: 0, count: 2048)

    init(onPCM: @escaping (UnsafeBufferPointer<Int16>) -> Void) {
        self.onPCM = onPCM
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sampleBuffer: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .audio,
              sampleBuffer.isValid,
              sampleBuffer.numSamples > 0,
              let asbd = sampleBuffer.formatDescription?.audioStreamBasicDescription,
              asbd.mFormatID == kAudioFormatLinearPCM,
              asbd.mBitsPerChannel == 32,
              asbd.mFormatFlags & kAudioFormatFlagIsFloat != 0,
              asbd.mSampleRate == 48_000,
              asbd.mChannelsPerFrame == 2 else { return }

        let frames = sampleBuffer.numSamples
        let needed = frames * 2
        if scratch.count < needed {
            scratch = [Int16](repeating: 0, count: needed)
        }
        try? sampleBuffer.withAudioBufferList { channels, _ in
            let planar = (asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0
            guard channels.count == (planar ? 2 : 1) else { return }
            if planar {
                guard let lp = channels[0].mData?.assumingMemoryBound(to: Float.self),
                      let rp = channels[1].mData?.assumingMemoryBound(to: Float.self) else { return }
                for i in 0..<frames {
                    let l = max(-1.0, min(1.0, lp[i]))
                    let r = max(-1.0, min(1.0, rp[i]))
                    scratch[i * 2] = Int16(l * 32767.0)
                    scratch[i * 2 + 1] = Int16(r * 32767.0)
                }
            } else {
                guard let sp = channels[0].mData?.assumingMemoryBound(to: Float.self) else { return }
                for i in 0..<(frames * 2) {
                    let v = max(-1.0, min(1.0, sp[i]))
                    scratch[i] = Int16(v * 32767.0)
                }
            }
            scratch.withUnsafeBufferPointer { buf in
                onPCM(UnsafeBufferPointer(start: buf.baseAddress, count: needed))
            }
        }
    }
}

extension TailRTCSession {
    private static func samples48k(forNanoseconds ns: UInt64) -> UInt32 {
        let wholeMs = ns / 1_000_000
        let remNs = ns % 1_000_000
        let samples = (wholeMs &* 48) &+ ((remNs &* 48) / 1_000_000)
        return UInt32(truncatingIfNeeded: samples)
    }

    @MainActor
    func enableAudioPipeline() {
        audioLock.withLock {
            if opusEncoder == nil {
                if lastAudioHostTimeNs != 0 {
                    let nowNs = DispatchTime.now().uptimeNanoseconds
                    if nowNs > lastAudioHostTimeNs {
                        audioRtpTimestamp &+= Self.samples48k(forNanoseconds: nowNs - lastAudioHostTimeNs)
                        lastAudioHostTimeNs = nowNs
                    }
                }
                opusEncoder = AudioToolboxOpusEncoder()
            }
        }
        hasAudio = true
        guard useSystemAudioCapture, systemAudioCaptureTask == nil else { return }
        let output = TailRTCSystemAudioOutput { [weak self] pcm in
            self?.pushAudioPCM(pcm, hostTime: 0)
        }
        systemAudioOutput = output
        systemAudioCaptureTask = Task {
            let content = try await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: true)
            try Task.checkCancellation()
            guard let display = content.displays.first else {
                throw MediaError("No display available for system audio capture.")
            }
            let filter = SCContentFilter(display: display, excludingWindows: [])
            let config = SCStreamConfiguration()
            config.width = 2
            config.height = 2
            config.minimumFrameInterval = CMTime(value: 1, timescale: 1)
            config.capturesAudio = true
            config.excludesCurrentProcessAudio = true
            config.sampleRate = 48_000
            config.channelCount = 2

            let stream = SCStream(filter: filter, configuration: config, delegate: nil)
            try stream.addStreamOutput(output, type: .audio, sampleHandlerQueue: output.queue)
            if Task.isCancelled {
                try? stream.removeStreamOutput(output, type: .audio)
                throw CancellationError()
            }
            try await stream.startCapture()
            if Task.isCancelled {
                try? await stream.stopCapture()
                try? stream.removeStreamOutput(output, type: .audio)
                throw CancellationError()
            }
            return stream
        }
    }

    @MainActor
    private func stopSystemAudioCapture() {
        let output = systemAudioOutput
        if let task = systemAudioCaptureTask {
            task.cancel()
            Task {
                if let stream = try? await task.value {
                    try? await stream.stopCapture()
                    if let output {
                        try? stream.removeStreamOutput(output, type: .audio)
                    }
                }
            }
        }
        systemAudioCaptureTask = nil
        systemAudioOutput = nil
    }

    @MainActor
    func disableAudioPipeline() {
        stopSystemAudioCapture()
        audioLock.withLock {
            opusEncoder = nil
        }
        hasAudio = false
    }

    func pushAudioPCM(_ interleavedInt16: UnsafeBufferPointer<Int16>, hostTime _: UInt64) {
        audioLock.withLock {
            guard let activeRTC = audioRTC, let encoder = opusEncoder else { return }
            let nowNs = DispatchTime.now().uptimeNanoseconds
            if lastAudioHostTimeNs != 0 && nowNs > lastAudioHostTimeNs {
                let gapNs = nowNs - lastAudioHostTimeNs
                if gapNs > 100_000_000 {
                    audioRtpTimestamp &+= Self.samples48k(forNanoseconds: gapNs)
                    lastAudioHostTimeNs = nowNs
                }
            }
            encoder.pushPCM(interleavedInt16) { opusPtr, opusLen in
                let ts = audioRtpTimestamp
                audioRtpTimestamp &+= UInt32(AudioToolboxOpusEncoder.frameCountPerPacket)
                lastAudioHostTimeNs = nowNs
                _ = tailrtc_send_audio_packet(activeRTC, opusPtr, opusLen, ts)
            }
        }
    }
}
