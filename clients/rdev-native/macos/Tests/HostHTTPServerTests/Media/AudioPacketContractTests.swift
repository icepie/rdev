import CTailRTC
import Foundation
import XCTest
@testable import TailRemote

final class AudioPacketContractTests: XCTestCase {
    func testStereoEncoderPacketContinuity() throws {
        let encoder = try XCTUnwrap(AudioToolboxOpusEncoder())
        var config = tailrtc_config_t()
        let rtc = try XCTUnwrap(tailrtc_create(&config))
        defer { tailrtc_destroy(rtc) }
        var pcm = [Int16](repeating: 0, count: 1920)
        pcm.withUnsafeBufferPointer { encoder.pushPCM($0) { _, _ in } }
        var random: UInt64 = 0x7620_408e_1234_abcd
        var count = 0
        var failures = 0
        var largest = 0
        for frame in 0..<600 {
            for i in 0..<960 {
                let t = Double(frame * 960 + i) / 48_000
                for channel in 0..<2 {
                    random ^= random << 13
                    random ^= random >> 7
                    random ^= random << 17
                    let noise = Double(Int16(truncatingIfNeeded: random)) / 32768
                    let frequency = 210.0 + Double(channel) * 123.0 + t * 170.0
                    var tone = 0.0
                    for harmonic in 1...8 {
                        tone += sin(2 * .pi * frequency * Double(harmonic) * t) / Double(harmonic)
                    }
                    let impulse = i < 4 && frame % 3 == 0 ? 0.8 : 0.0
                    let signal: Double
                    switch (frame / 100) % 6 {
                    case 0: signal = sin(2 * .pi * (channel == 0 ? 440.0 : 660.0) * t) * 0.8
                    case 1: signal = frame % 10 < 5 ? 0 : noise * 0.7
                    case 2: signal = tone * 0.35
                    case 3: signal = noise * 0.8
                    case 4: signal = impulse
                    default: signal = noise * 0.2 + tone * 0.2 + impulse
                    }
                    let value = max(-1.0, min(1.0, signal))
                    pcm[i * 2 + channel] = Int16(value * 32767)
                }
            }
            pcm.withUnsafeBufferPointer { samples in
                encoder.pushPCM(samples) { packet, bytes in
                    count += 1
                    largest = max(largest, bytes)
                    if bytes > Int(TAILRTC_AUDIO_MAX_PAYLOAD) || tailrtc_send_audio_packet(rtc, packet, bytes, UInt32(count) * 960) != 0 {
                        failures += 1
                    }
                }
            }
        }
        print("audio encoder contract: packets=\(count)/600 rejected=\(failures) maxBytes=\(largest)")
        XCTAssertEqual(count, 600)
        XCTAssertEqual(failures, 0)
        XCTAssertLessThanOrEqual(largest + 22, 1240)
    }
}
