import Foundation

enum BinaryControlFrame: Equatable {
    struct ClipboardFileRecord: Equatable {
        let size: UInt64
        let token: String
        let name: String
    }

    case cursorEmbedded(Bool)
    case cursorShape(String)
    case clipboardText(fetch: Bool, text: String)
    case clipboardFile([ClipboardFileRecord])
    case sasResult(Bool)
    case clipboardRich
    case hostUpdate(stateCode: UInt8, progressPct: UInt8, available: String, error: String, notes: String)

    static let maxClipboardFileRecords = 32

    private static func appendUInt16LE(_ value: UInt16, to data: inout Data) {
        var le = value.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    private static func appendUInt32LE(_ value: UInt32, to data: inout Data) {
        var le = value.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    private static func appendUInt64LE(_ value: UInt64, to data: inout Data) {
        var le = value.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    private static func readUInt16LE(_ base: UnsafePointer<UInt8>, at offset: Int) -> UInt16 {
        UInt16(base[offset]) | (UInt16(base[offset + 1]) << 8)
    }

    private static func readUInt32LE(_ base: UnsafePointer<UInt8>, at offset: Int) -> UInt32 {
        UInt32(base[offset])
            | (UInt32(base[offset + 1]) << 8)
            | (UInt32(base[offset + 2]) << 16)
            | (UInt32(base[offset + 3]) << 24)
    }

    private static func readUInt64LE(_ base: UnsafePointer<UInt8>, at offset: Int) -> UInt64 {
        let lo = UInt64(readUInt32LE(base, at: offset))
        let hi = UInt64(readUInt32LE(base, at: offset + 4))
        return lo | (hi << 32)
    }

    static func encodeCursorEmbedded(_ embedded: Bool) -> Data {
        Data([0x10, embedded ? 1 : 0])
    }

    static func encodeCursorShape(_ shape: String) -> Data {
        let bytes = Array(shape.utf8.prefix(Int(UInt8.max)))
        var data = Data(capacity: 2 + bytes.count)
        data.append(0x11)
        data.append(UInt8(bytes.count))
        data.append(contentsOf: bytes)
        return data
    }

    static func encodeClipboardText(_ text: String) -> Data {
        let bytes = Array(text.utf8)
        var data = Data(capacity: 6 + bytes.count)
        data.append(0x12)
        data.append(0x00)
        appendUInt32LE(UInt32(bytes.count), to: &data)
        data.append(contentsOf: bytes)
        return data
    }

    static func encodeClipboardTextFetch() -> Data {
        Data([0x12, 0x01, 0x00, 0x00, 0x00, 0x00])
    }

    static func encodeClipboardFiles(_ files: [ClipboardFileRecord]) -> Data? {
        var encodedRecords: [(size: UInt64, token: [UInt8], name: [UInt8])] = []
        encodedRecords.reserveCapacity(min(files.count, maxClipboardFileRecords))
        for file in files {
            if encodedRecords.count >= maxClipboardFileRecords { break }
            let tokenBytes = Array(file.token.utf8)
            let nameBytes = Array(file.name.utf8)
            guard tokenBytes.count <= Int(UInt16.max), nameBytes.count <= Int(UInt16.max) else { continue }
            encodedRecords.append((file.size, tokenBytes, nameBytes))
        }
        guard !encodedRecords.isEmpty else { return nil }
        var data = Data()
        data.append(0x13)
        appendUInt16LE(UInt16(encodedRecords.count), to: &data)
        for rec in encodedRecords {
            appendUInt64LE(rec.size, to: &data)
            appendUInt16LE(UInt16(rec.token.count), to: &data)
            data.append(contentsOf: rec.token)
            appendUInt16LE(UInt16(rec.name.count), to: &data)
            data.append(contentsOf: rec.name)
        }
        return data
    }

    static func encodeSASResult(_ ok: Bool) -> Data {
        Data([0x14, ok ? 1 : 0])
    }

    static func encodeClipboardRich() -> Data {
        Data([0x15])
    }

    static func hostUpdateStateCode(for state: String) -> UInt8? {
        switch state {
        case "idle": return 0
        case "checking": return 1
        case "available": return 2
        case "downloading": return 3
        case "verifying": return 4
        case "installing": return 5
        case "error": return 6
        default: return nil
        }
    }

    static func encodeHostUpdate(
        stateCode: UInt8,
        progressPct: UInt8 = 255,
        available: String,
        error: String,
        notes: String = ""
    ) -> Data? {
        guard stateCode <= 6, progressPct <= 100 || progressPct == 255 else { return nil }
        let availBytes = Array(available.utf8)
        let errBytes = Array(error.utf8)
        let notesBytes = Array(notes.utf8)
        guard availBytes.count <= Int(UInt16.max),
              errBytes.count <= Int(UInt16.max),
              notesBytes.count <= Int(UInt16.max) else { return nil }
        var data = Data(capacity: 9 + availBytes.count + errBytes.count + notesBytes.count)
        data.append(0x16)
        data.append(stateCode)
        data.append(progressPct)
        appendUInt16LE(UInt16(availBytes.count), to: &data)
        data.append(contentsOf: availBytes)
        appendUInt16LE(UInt16(errBytes.count), to: &data)
        data.append(contentsOf: errBytes)
        appendUInt16LE(UInt16(notesBytes.count), to: &data)
        data.append(contentsOf: notesBytes)
        return data
    }

    static func encodeHostUpdate(from payload: [String: Any]) -> Data? {
        guard let state = payload["state"] as? String,
              let code = hostUpdateStateCode(for: state) else { return nil }
        let progressPct: UInt8
        if let raw = payload["progress"] as? Double, raw.isFinite {
            progressPct = UInt8(max(0, min(100, Int((raw * 100.0).rounded()))))
        } else if let num = payload["progress"] as? NSNumber {
            let raw = num.doubleValue
            progressPct = raw.isFinite ? UInt8(max(0, min(100, Int((raw * 100.0).rounded())))) : 255
        } else {
            progressPct = 255
        }
        let available = (payload["available"] as? String) ?? ""
        let error = (payload["error"] as? String) ?? ""
        let notes = (payload["notes"] as? String) ?? ""
        return encodeHostUpdate(stateCode: code, progressPct: progressPct, available: available, error: error, notes: notes)
    }

    static func decode(_ data: Data) -> BinaryControlFrame? {
        guard !data.isEmpty else { return nil }
        return data.withUnsafeBytes { raw -> BinaryControlFrame? in
            guard let base = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return nil }
            let count = raw.count
            switch base[0] {
            case 0x10:
                guard count >= 2 else { return nil }
                return .cursorEmbedded(base[1] != 0)
            case 0x11:
                guard count >= 2 else { return nil }
                let slen = Int(base[1])
                guard count >= 2 + slen else { return nil }
                let buf = UnsafeBufferPointer(start: base.advanced(by: 2), count: slen)
                guard let shape = String(bytes: buf, encoding: .utf8) else { return nil }
                return .cursorShape(shape)
            case 0x12:
                guard count >= 6 else { return nil }
                let flags = base[1]
                let tlen = Int(readUInt32LE(base, at: 2))
                if (flags & 1) != 0 {
                    return .clipboardText(fetch: true, text: "")
                }
                guard count >= 6 + tlen else { return nil }
                let buf = UnsafeBufferPointer(start: base.advanced(by: 6), count: tlen)
                guard let text = String(bytes: buf, encoding: .utf8) else { return nil }
                return .clipboardText(fetch: false, text: text)
            case 0x13:
                guard count >= 3 else { return nil }
                let recordCount = min(Int(readUInt16LE(base, at: 1)), maxClipboardFileRecords)
                var off = 3
                var files: [ClipboardFileRecord] = []
                files.reserveCapacity(recordCount)
                for _ in 0..<recordCount {
                    guard off + 12 <= count else { return nil }
                    let size = readUInt64LE(base, at: off)
                    off += 8
                    let tokenLen = Int(readUInt16LE(base, at: off))
                    off += 2
                    guard off + tokenLen + 2 <= count else { return nil }
                    let tokenBuf = UnsafeBufferPointer(start: base.advanced(by: off), count: tokenLen)
                    guard let token = String(bytes: tokenBuf, encoding: .utf8) else { return nil }
                    off += tokenLen
                    let nameLen = Int(readUInt16LE(base, at: off))
                    off += 2
                    guard off + nameLen <= count else { return nil }
                    let nameBuf = UnsafeBufferPointer(start: base.advanced(by: off), count: nameLen)
                    guard let name = String(bytes: nameBuf, encoding: .utf8) else { return nil }
                    off += nameLen
                    files.append(ClipboardFileRecord(size: size, token: token, name: name))
                }
                return files.isEmpty ? nil : .clipboardFile(files)
            case 0x14:
                guard count >= 2 else { return nil }
                return .sasResult(base[1] != 0)
            case 0x15:
                return .clipboardRich
            case 0x16:
                guard count >= 9 else { return nil }
                let stateCode = base[1]
                let progressPct = base[2]
                guard stateCode <= 6, progressPct <= 100 || progressPct == 255 else { return nil }
                var off = 3
                let availLen = Int(readUInt16LE(base, at: off))
                off += 2
                guard off + availLen + 2 <= count else { return nil }
                let availBuf = UnsafeBufferPointer(start: base.advanced(by: off), count: availLen)
                guard let available = String(bytes: availBuf, encoding: .utf8) else { return nil }
                off += availLen
                let errLen = Int(readUInt16LE(base, at: off))
                off += 2
                guard off + errLen + 2 <= count else { return nil }
                let errBuf = UnsafeBufferPointer(start: base.advanced(by: off), count: errLen)
                guard let error = String(bytes: errBuf, encoding: .utf8) else { return nil }
                off += errLen
                let notesLen = Int(readUInt16LE(base, at: off))
                off += 2
                guard off + notesLen <= count else { return nil }
                let notesBuf = UnsafeBufferPointer(start: base.advanced(by: off), count: notesLen)
                guard let notes = String(bytes: notesBuf, encoding: .utf8) else { return nil }
                return .hostUpdate(stateCode: stateCode, progressPct: progressPct, available: available, error: error, notes: notes)
            default:
                return nil
            }
        }
    }
}
