import Darwin
import Foundation

struct WireResponse {
    let status: Int
    let headers: [String: String]
    let body: Data

    var json: [String: Any] {
        (try? JSONSerialization.jsonObject(with: body) as? [String: Any]) ?? [:]
    }
}

struct SocketFailure: Error, CustomStringConvertible {
    let description: String
    init(_ operation: String) { description = "\(operation): \(String(cString: strerror(errno)))" }
}

/// A separate HTTP client: only Darwin sockets and HTTP/1.1 wire bytes.
final class TCPClient {
    private var fd: Int32
    private var buffer = Data()

    init(host: String = "127.0.0.1", port: UInt16) throws {
        fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw SocketFailure("socket") }
        var noSignal: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSignal, socklen_t(MemoryLayout.size(ofValue: noSignal)))
        var timeout = timeval(tv_sec: 10, tv_usec: 0)
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, socklen_t(MemoryLayout.size(ofValue: timeout)))
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout.size(ofValue: timeout)))
        var address = sockaddr_in()
        address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        address.sin_family = sa_family_t(AF_INET)
        address.sin_port = port.bigEndian
        address.sin_addr.s_addr = inet_addr(host)
        let result = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if result != 0 { close(); throw SocketFailure("connect") }
    }

    deinit { close() }

    func close(reset: Bool = false) {
        guard fd >= 0 else { return }
        if reset {
            var option = linger(l_onoff: 1, l_linger: 0)
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &option, socklen_t(MemoryLayout.size(ofValue: option)))
        }
        Darwin.close(fd)
        fd = -1
    }

    func write(_ string: String) throws { try write(Data(string.utf8)) }

    func write(_ data: Data) throws {
        try data.withUnsafeBytes { raw in
            var offset = 0
            while offset < raw.count {
                let count = Darwin.send(fd, raw.baseAddress!.advanced(by: offset), raw.count - offset, 0)
                guard count > 0 else { throw SocketFailure("send") }
                offset += count
            }
        }
    }

    func readable(milliseconds: Int32) -> Bool {
        if !buffer.isEmpty { return true }
        var descriptor = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
        return poll(&descriptor, 1, milliseconds) > 0
    }

    private func receive() throws {
        var bytes = [UInt8](repeating: 0, count: 64 * 1024)
        let count = recv(fd, &bytes, bytes.count, 0)
        guard count > 0 else { throw SocketFailure(count == 0 ? "connection closed" : "recv") }
        buffer.append(contentsOf: bytes.prefix(count))
    }

    private func take(_ count: Int) throws -> Data {
        while buffer.count < count { try receive() }
        let result = Data(buffer.prefix(count))
        buffer.removeFirst(count)
        return result
    }

    private func line() throws -> String {
        let delimiter = Data("\r\n".utf8)
        while buffer.range(of: delimiter) == nil { try receive() }
        let range = buffer.range(of: delimiter)!
        let result = String(decoding: buffer[..<range.lowerBound], as: UTF8.self)
        buffer.removeSubrange(..<range.upperBound)
        return result
    }

    func response(head: Bool = false) throws -> WireResponse {
        let statusLine = try line()
        guard let status = Int(statusLine.split(separator: " ").dropFirst().first ?? "") else {
            throw SocketFailure("invalid HTTP status: \(statusLine)")
        }
        var headers: [String: String] = [:]
        while true {
            let value = try line()
            if value.isEmpty { break }
            guard let colon = value.firstIndex(of: ":") else { throw SocketFailure("invalid header") }
            headers[String(value[..<colon]).lowercased()] = value[value.index(after: colon)...]
                .trimmingCharacters(in: .whitespaces)
        }
        var body = Data()
        if !head && status >= 200 && status != 204 && status != 304 {
            if headers["transfer-encoding"]?.lowercased() == "chunked" {
                while true {
                    let sizeLine = try line().split(separator: ";")[0]
                    guard let size = Int(sizeLine, radix: 16) else { throw SocketFailure("invalid chunk size") }
                    if size == 0 {
                        while !(try line()).isEmpty {}
                        break
                    }
                    body.append(try take(size))
                    guard try take(2) == Data("\r\n".utf8) else { throw SocketFailure("invalid chunk terminator") }
                }
            } else if let length = headers["content-length"].flatMap(Int.init) {
                body = try take(length)
            } else {
                throw SocketFailure("response has no body framing")
            }
        }
        return WireResponse(status: status, headers: headers, body: body)
    }
}
