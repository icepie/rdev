import CoreVideo
import Darwin
import Foundation

/// Generates synthetic IOSurface-backed NV12 CVPixelBuffers with high spatial/temporal
/// detail (so VideoToolbox generates realistic bitrate for BWE tests) and 48 kHz stereo PCM audio.
final class SyntheticVideoGenerator {
    let width: Int
    let height: Int
    private var pool: CVPixelBufferPool?
    private var frameIndex: UInt64 = 0
    /// Precomputed high-entropy luma strip so each frame renders in < 0.3 ms while defeating
    /// trivial inter-frame skip compression.
    private let textureRow: [UInt8]

    init(width: Int = 1280, height: Int = 720) {
        self.width = width
        self.height = height

        var rng: UInt64 = 0xD1B54A32_D192ED03
        var strip = [UInt8](repeating: 128, count: width * 2)
        // 8-pixel-wide blocks give structured desktop-like detail that scales smoothly across
        // VideoToolbox QP (from ~1.0 Mbps under a 2 Mbps cap up to ~6-8 Mbps unconstrained).
        var i = 0
        while i < strip.count {
            rng &+= 0x9e3779b97f4a7c15
            var z = rng
            z = (z ^ (z >> 30)) &* 0xbf58476d1ce4e5b9
            z = (z ^ (z >> 27)) &* 0x94d049bb133111eb
            z ^= (z >> 31)
            let val = UInt8(32 + (z % 192))
            for k in 0..<8 where i + k < strip.count {
                strip[i + k] = val
            }
            i += 8
        }
        self.textureRow = strip

        let attrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            kCVPixelBufferWidthKey: width,
            kCVPixelBufferHeightKey: height,
            kCVPixelBufferIOSurfacePropertiesKey: [:] as [CFString: Any]
        ]
        var createdPool: CVPixelBufferPool?
        CVPixelBufferPoolCreate(nil, nil, attrs as CFDictionary, &createdPool)
        self.pool = createdPool
    }

    /// Generates the next synthetic frame and stamps a 32-bit optical frame tag
    /// (16-bit frameID + 16-bit bitwise complement) into the top-left 16x16 luma blocks
    /// so black-box receivers can measure exact capture-to-render latency across any codec/backend.
    func nextTaggedFrame(highEntropy: Bool = false) -> (pixelBuffer: CVPixelBuffer, frameID: UInt16)? {
        guard let pool else { return nil }
        var pb: CVPixelBuffer?
        guard CVPixelBufferPoolCreatePixelBuffer(nil, pool, &pb) == kCVReturnSuccess,
              let pixelBuffer = pb else { return nil }

        let idx = frameIndex
        frameIndex &+= 1
        let frameID = UInt16(truncatingIfNeeded: idx)

        CVPixelBufferLockBaseAddress(pixelBuffer, [])
        defer { CVPixelBufferUnlockBaseAddress(pixelBuffer, []) }

        // Plane 0: Y (luma)
        if let yBase = CVPixelBufferGetBaseAddressOfPlane(pixelBuffer, 0)?.assumingMemoryBound(to: UInt8.self) {
            let yStride = CVPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 0)
            if highEntropy {
                // Realistic desktop-like scene: counter-scrolling structured bands + moving UI blocks.
                // Naturally demands ~4-8 Mbps at 720p30 when unconstrained, and quantizes cleanly to ~1.4-1.8 Mbps under a 2 Mbps cap.
                textureRow.withUnsafeBufferPointer { tex in
                    guard let texBase = tex.baseAddress else { return }
                    let scrollR = Int((idx * 16) % UInt64(width))
                    let scrollL = width - 1 - Int((idx * 16) % UInt64(width))
                    for row in 0..<height {
                        let rowPtr = yBase + row * yStride
                        let band = (row / 24) & 3
                        if band == 0 {
                            let offset = (scrollR + (row / 8) * 32) % width
                            memcpy(rowPtr, texBase + offset, width)
                        } else if band == 2 {
                            let offset = (scrollL + (row / 8) * 48) % width
                            memcpy(rowPtr, texBase + offset, width)
                        } else {
                            let baseLuma = UInt8(36 + ((row / 4 + Int(idx * 4)) % 176))
                            memset(rowPtr, Int32(baseLuma), width)
                        }
                    }
                    // Moving bright/dark UI block across the frame (clamped for small frame sizes)
                    let boxW = min(160, width)
                    let boxH = min(96, height)
                    if boxW > 0 && boxH > 0 {
                        let boxX = Int((idx * 23) % UInt64(max(1, width - boxW + 1)))
                        let boxY = Int((idx * 13) % UInt64(max(1, height - boxH + 1)))
                        for r in boxY..<(boxY + boxH) {
                            memset(yBase + r * yStride + boxX, Int32((r & 8) == 0 ? 224 : 32), boxW)
                        }
                    }
                }
            } else {
                // Fast animated gradient + moving bar for clean/functional tests (clamped for small widths).
                let barW = min(64, width)
                let barX = barW > 0 ? Int((idx * 16) % UInt64(max(1, width - barW + 1))) : 0
                for row in 0..<height {
                    let rowPtr = yBase + row * yStride
                    let baseLuma = UInt8(32 + ((row / 4 + Int(idx * 3)) % 180))
                    memset(rowPtr, Int32(baseLuma), width)
                    if barW > 0 {
                        memset(rowPtr + barX, 230, barW)
                    }
                }
            }

            // Stamp 32-bit optical frame tag (16-bit frameID in upper bits, ~frameID in lower bits)
            // as 16x16 high-contrast luma blocks in rows 0..<16 (512 px wide; fits >= 640 px frames).
            if width >= 512 && height >= 16 {
                let tag: UInt32 = (UInt32(frameID) << 16) | UInt32(~frameID)
                for bit in 0..<32 {
                    let isOne = ((tag >> (31 - bit)) & 1) != 0
                    let luma: Int32 = isOne ? 235 : 16
                    let x0 = bit * 16
                    for r in 0..<16 {
                        memset(yBase + r * yStride + x0, luma, 16)
                    }
                }
            }
        }

        // Plane 1: CbCr (interleaved chroma, half width & height)
        if let uvBase = CVPixelBufferGetBaseAddressOfPlane(pixelBuffer, 1)?.assumingMemoryBound(to: UInt8.self) {
            let uvStride = CVPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 1)
            let uvHeight = height / 2
            let cb = UInt8(80 + ((idx * 5) % 96))
            let cr = UInt8(80 + ((idx * 7 + 40) % 96))
            var pattern: [UInt8] = [cb, cr, cb, cr]
            for row in 0..<uvHeight {
                memset_pattern4(uvBase + row * uvStride, &pattern, width)
            }
        }

        return (pixelBuffer, frameID)
    }
}

final class SyntheticAudioGenerator {
    let sampleRate: Double = 48_000
    let framesPerChunk: Int = 480 // 10 ms at 48 kHz
    private var sampleIndex: UInt64 = 0

    func fill10msChunk(into pcm: inout [Int16]) {
        let needed = framesPerChunk * 2
        if pcm.count != needed {
            pcm = [Int16](repeating: 0, count: needed)
        }
        let leftOmega = 2.0 * Double.pi * 440.0 / sampleRate
        let rightOmega = 2.0 * Double.pi * 660.0 / sampleRate
        for i in 0..<framesPerChunk {
            let t = Double(sampleIndex)
            pcm[i * 2] = Int16(sin(leftOmega * t) * 12_000.0)
            pcm[i * 2 + 1] = Int16(sin(rightOmega * t) * 12_000.0)
            sampleIndex &+= 1
        }
    }
}
