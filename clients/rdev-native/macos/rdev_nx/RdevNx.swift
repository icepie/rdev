import Foundation
import Darwin
import CryptoKit

#if !RDEV_RELEASE
let VERSION = "dev"
#endif
var gInsecureTLS = ProcessInfo.processInfo.environment["RDEV_NX_INSECURE"] == "1"
var gDebug = ProcessInfo.processInfo.environment["RDEV_NX_DEBUG"] == "1"

func logLine(_ s: String) {
    let f = ISO8601DateFormatter()
    FileHandle.standardError.write(Data("[\(f.string(from: Date()))] rdev-client-nx: \(s)\n".utf8))
}

func jsonEscape(_ s: String) -> String {
    var out = ""
    for u in s.unicodeScalars {
        switch u.value {
        case 34: out += "\\\""
        case 92: out += "\\\\"
        case 10: out += "\\n"
        case 13: out += "\\r"
        case 9: out += "\\t"
        case 0..<32: out += String(format: "\\u%04x", u.value)
        default: out.unicodeScalars.append(u)
        }
    }
    return out
}

func randomHex(_ bytes: Int) -> String {
    var buf = [UInt8](repeating: 0, count: bytes)
    _ = SecRandomCopyBytes(kSecRandomDefault, buf.count, &buf)
    return buf.map { String(format: "%02x", $0) }.joined()
}

func sha256File(_ handle: FileHandle, limit: Int64) -> String? {
    do {
        try handle.seek(toOffset: 0)
        var hasher = SHA256()
        var left = limit
        while left != 0 {
            let want = left < 0 ? 65536 : Int(min(65536, left))
            guard let data = try handle.read(upToCount: want), !data.isEmpty else { break }
            hasher.update(data: data)
            if left > 0 { left -= Int64(data.count) }
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    } catch {
        return nil
    }
}

func parseJSON(_ s: String) -> [String: Any] {
    guard let obj = try? JSONSerialization.jsonObject(with: Data(s.utf8)) else { return [:] }
    return obj as? [String: Any] ?? [:]
}

func sendJSON(_ ws: WS, _ obj: [String: Any]) {
    guard let data = try? JSONSerialization.data(withJSONObject: obj) else { return }
    ws.send(data, binary: false)
}

func sendTelemetry(_ ws: WS, _ message: UnsafeMutablePointer<CChar>?) {
    guard let message else { return }
    defer { nx_telemetry_free(message) }
    ws.send(Data(String(cString: message).utf8), binary: false)
}

func makePipePair() -> (Int32, Int32)? {
    var fds: [Int32] = [-1, -1]
    let rc = fds.withUnsafeMutableBufferPointer { pipe($0.baseAddress) }
    return rc == 0 ? (fds[0], fds[1]) : nil
}

func findSftpServer() -> String? {
    let fm = FileManager.default
    if let env = ProcessInfo.processInfo.environment["RDEV_SFTP_SERVER"], !env.isEmpty, fm.isExecutableFile(atPath: env) {
        return env
    }
    for p in ["/usr/libexec/sftp-server", "/usr/libexec/openssh/sftp-server", "/usr/lib/ssh/sftp-server", "/usr/local/libexec/sftp-server"] {
        if fm.isExecutableFile(atPath: p) { return p }
    }
    return nil
}

func i64(_ obj: [String: Any], _ key: String, _ fallback: Int64 = 0) -> Int64 {
    if let v = obj[key] as? NSNumber { return v.int64Value }
    return fallback
}

func boolValue(_ obj: [String: Any], _ key: String, _ fallback: Bool = false) -> Bool {
    if let v = obj[key] as? NSNumber { return v.boolValue }
    return fallback
}

final class WS: NSObject, URLSessionWebSocketDelegate {
    let url: URL
    let quic: UInt64
    lazy var session: URLSession = {
        let cfg = URLSessionConfiguration.ephemeral
        cfg.timeoutIntervalForRequest = 60
        return URLSession(configuration: cfg, delegate: self, delegateQueue: nil)
    }()
    lazy var task: URLSessionWebSocketTask = session.webSocketTask(with: url)
    private let sendQueue = DispatchQueue(label: "rdev.nx.ws.send")
    init(_ url: URL, quic: UInt64 = 0) {
        self.url = url
        self.quic = quic
        super.init()
        if quic == 0 { task.resume() }
    }
    private let ioLock = NSLock()
    private var io: UInt64 = 0
    weak var client: Client?
    func startIO(_ client: Client, _ device: String, _ fingerprint: String, telemetry: Bool) {
        self.client = client
        let ctx = Unmanaged.passUnretained(self).toOpaque()
        let id = nx_io_start(client.server, fingerprint, device, client.identity, client.proof, telemetry ? 1 : 0, ctx) {
            ctx, bytes, size, binary in
            guard let ctx, let bytes else { return }
            let ws = Unmanaged<WS>.fromOpaque(ctx).takeUnretainedValue()
            let data = Data(bytes: bytes, count: size)
            if binary != 0 { ws.client?.handleBinary(ws, data) }
            else { ws.client?.handleText(ws, String(decoding: data, as: UTF8.self), fromIO: true) }
        }
        ioLock.lock()
        io = id
        ioLock.unlock()
    }

    @discardableResult
    func send(_ data: Data, binary: Bool) -> Bool {
        if quic != 0 {
            return data.withUnsafeBytes { bytes in
                nx_quic_write(quic, bytes.baseAddress, bytes.count) == 0
            }
        }
        ioLock.lock()
        let link = io
        ioLock.unlock()
        if link != 0 {
            let sent = data.withUnsafeBytes { bytes in
                nx_io_write(link, bytes.baseAddress, bytes.count, binary ? 1 : 0)
            }
            if sent != 0 { return sent > 0 }
        }
        let text = binary ? nil : String(data: data, encoding: .utf8)
        sendQueue.async {
            let msg: URLSessionWebSocketTask.Message
            if binary { msg = .data(data) } else { msg = .string(text ?? "") }
            let sem = DispatchSemaphore(value: 0)
            self.task.send(msg) { err in
                if let err = err, gDebug { logLine("ws send error: \(err)") }
                sem.signal()
            }
            _ = sem.wait(timeout: .now() + 15)
        }
        return true
    }
    func sendText(_ s: String) { send(Data(s.utf8), binary: false) }
    func receive() async throws -> URLSessionWebSocketTask.Message {
        if quic == 0 { return try await task.receive() }
        while !Task.isCancelled {
            var bytes: UnsafeMutableRawPointer?
            let count = nx_quic_read(quic, &bytes)
            if count < 0 { throw URLError(.networkConnectionLost) }
            if let bytes, count > 0 {
                return .data(Data(bytesNoCopy: bytes, count: Int(count), deallocator: .free))
            }
            await Task.yield()
        }
        throw CancellationError()
    }
    func close() {
        if quic != 0 { nx_quic_close(quic); return }
        ioLock.lock()
        let link = io
        io = 0
        ioLock.unlock()
        nx_io_stop(link)
        task.cancel(with: .normalClosure, reason: nil)
        session.invalidateAndCancel()
    }
    func urlSession(_ session: URLSession, webSocketTask: URLSessionWebSocketTask, didOpenWithProtocol protocol: String?) {
        if gDebug { logLine("websocket open") }
    }
    func urlSession(_ session: URLSession, webSocketTask: URLSessionWebSocketTask, didCloseWith closeCode: URLSessionWebSocketTask.CloseCode, reason: Data?) {
        if gDebug { logLine("websocket closed code=\(closeCode.rawValue)") }
    }
    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        if let error = error, gDebug { logLine("websocket task error: \(error)") }
    }
    func urlSession(_ session: URLSession, didReceive challenge: URLAuthenticationChallenge, completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        if gInsecureTLS, challenge.protectionSpace.authenticationMethod == NSURLAuthenticationMethodServerTrust,
           let trust = challenge.protectionSpace.serverTrust {
            completionHandler(.useCredential, URLCredential(trust: trust))
        } else {
            completionHandler(.performDefaultHandling, nil)
        }
    }
    func urlSession(_ session: URLSession, task: URLSessionTask, didReceive challenge: URLAuthenticationChallenge, completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        if gInsecureTLS, challenge.protectionSpace.authenticationMethod == NSURLAuthenticationMethodServerTrust,
           let trust = challenge.protectionSpace.serverTrust {
            completionHandler(.useCredential, URLCredential(trust: trust))
        } else {
            completionHandler(.performDefaultHandling, nil)
        }
    }
}

func sendText(_ ws: WS, _ s: String) { ws.sendText(s) }
func sendBinary(_ ws: WS, _ type: UInt8, _ id: String, _ data: Data) {
    let idb = Array(id.utf8)
    if idb.count > 255 { return }
    var out = Data([type, UInt8(idb.count)])
    out.append(contentsOf: idb)
    out.append(data)
    ws.send(out, binary: true)
}
@discardableResult
func sendBinaryOffset(_ ws: WS, _ type: UInt8, _ id: String, _ offset: Int64, _ data: Data) -> Bool {
    let idb = Array(id.utf8)
    if idb.count > 255 { return false }
    var out = Data([type, UInt8(idb.count)])
    out.append(contentsOf: idb)
    var off = UInt64(bitPattern: offset).bigEndian
    withUnsafeBytes(of: &off) { out.append(contentsOf: $0) }
    out.append(data)
    return ws.send(out, binary: true)
}

func sendTransferError(_ ws: WS, _ task: String, _ path: String, _ error: String) {
    sendText(ws, "{\"type\":\"file_transfer_error\",\"taskId\":\"\(jsonEscape(task))\",\"path\":\"\(jsonEscape(path))\",\"error\":\"\(jsonEscape(error))\"}")
}

func sendTunnelFrame(_ ws: WS, _ type: UInt8, _ id: UInt64, _ data: Data) {
    var out = Data([type])
    var be = id.bigEndian
    withUnsafeBytes(of: &be) { out.append(contentsOf: $0) }
    out.append(data)
    ws.send(out, binary: true)
}

func readBE64(_ data: Data, _ start: Int) -> UInt64 {
    var v: UInt64 = 0
    for i in 0..<8 { v = (v << 8) | UInt64(data[start + i]) }
    return v
}

final class TunnelStream {
    let id: UInt64
    let ws: WS
    let cond = NSCondition()
    var queue: [Data] = []
    var closed = false
    var fd: Int32 = -1
    init(id: UInt64, ws: WS) { self.id = id; self.ws = ws }
    func enqueue(_ d: Data) {
        cond.lock()
        if !closed { queue.append(d); cond.signal() }
        cond.unlock()
    }
    func close() {
        cond.lock()
        closed = true
        if fd >= 0 { _ = Darwin.shutdown(fd, SHUT_RDWR) }
        cond.broadcast()
        cond.unlock()
    }
}

final class ForwardState {
    let id: String
    let fd: Int32
    var started = false
    var closed = false
    init(id: String, fd: Int32) { self.id = id; self.fd = fd }
}

final class ListenerState {
    let id: String
    let fd: Int32
    var closed = false
    init(id: String, fd: Int32) { self.id = id; self.fd = fd }
}

final class TermSession {
    let id: String
    var inFd: Int32
    let outFd: Int32
    let errFd: Int32
    let isPty: Bool
    let pid: pid_t
    init(id: String, inFd: Int32, outFd: Int32, errFd: Int32, isPty: Bool, pid: pid_t) {
        self.id = id
        self.inFd = inFd
        self.outFd = outFd
        self.errFd = errFd
        self.isPty = isPty
        self.pid = pid
    }
}

final class Upload {
    let id: String
    let path: String
    let part: String
    let handle: FileHandle
    var offset: Int64
    let size: Int64
    let sha: String
    init(id: String, path: String, part: String, handle: FileHandle, offset: Int64, size: Int64, sha: String) {
        self.id = id; self.path = path; self.part = part; self.handle = handle; self.offset = offset; self.size = size; self.sha = sha
    }
}

final class Client {
    var server: String
    var clientID: String
    var password: String
    var displayName: String
    var shell: String
    var localAddr: String
    var localKey: String
    var reconnectMinMs: Int
    var reconnectMaxMs: Int
    var identity = ""
    var proof = ""
    var instanceID = ""
    let lock = NSLock()
    var terms: [String: TermSession] = [:]
    var uploads: [String: Upload] = [:]
    var stopped = false
    var activeID = ""
    var telemetryIntervalMs = 15000
    var telemetryDetail = false
    var telemetryNext = Date.distantPast
    var telemetryCollector: UInt64
    var forwards: [String: ForwardState] = [:]
    var listeners: [String: ListenerState] = [:]

    init(server: String, id: String, password: String, displayName: String, shell: String, localAddr: String, localKey: String, minMs: Int, maxMs: Int) {
        self.telemetryCollector = nx_telemetry_start()
        self.server = server; self.clientID = id; self.password = password; self.displayName = displayName
        self.shell = shell; self.localAddr = localAddr; self.localKey = localKey
        self.reconnectMinMs = minMs; self.reconnectMaxMs = maxMs
    }

    func loadIdentity() -> Bool {
        var id = [CChar](repeating: 0, count: 65)
        var pr = [CChar](repeating: 0, count: 65)
        let legacy = "nx-" + ProcessInfo.processInfo.hostName
        guard let assigned = nx_identity(server, clientID, legacy, &id, &pr) else { return false }
        defer { free(assigned) }
        clientID = String(cString: assigned)
        identity = String(cString: id)
        proof = String(cString: pr)
        return true
    }

    func runTelemetry(_ ws: WS) async {
        while !stopped && !Task.isCancelled {
            try? await Task.sleep(nanoseconds: 200_000_000)
            lock.lock()
            let now = Date()
            let due = now >= telemetryNext
            let interval = telemetryIntervalMs
            let detail = telemetryDetail
            if due { telemetryNext = now.addingTimeInterval(Double(interval) / 1000.0) }
            lock.unlock()
            if due {
                sendTelemetry(ws, nx_telemetry_collect(telemetryCollector, CInt(interval), detail ? 1 : 0))
            }
        }
    }

    func startTerminal(_ ws: WS, _ root: [String: Any]) {
        guard let id = root["sessionId"] as? String, !id.isEmpty else { return }
        let command = root["command"] as? String ?? ""
        let subsystem = root["subsystem"] as? String ?? ""
        let cwd = root["cwd"] as? String ?? ""
        let term = root["term"] as? String ?? "xterm-256color"
        let rows = UInt16(max(1, min(10000, i64(root, "rows", 24))))
        let cols = UInt16(max(1, min(10000, i64(root, "cols", 80))))
        let requestPty = boolValue(root, "pty", false)
        if gDebug { logLine("new_session subsystem=\(subsystem) pty=\(requestPty)") }
        let shellPath = shell.isEmpty ? (ProcessInfo.processInfo.environment["SHELL"] ?? "/bin/zsh") : shell
        var session: TermSession
        if requestPty {
            var win = winsize(ws_row: rows, ws_col: cols, ws_xpixel: 0, ws_ypixel: 0)
            var master: Int32 = 0
            let pid = forkpty(&master, nil, nil, &win)
            if pid == 0 {
                setenv("TERM", term, 1)
                setenv("COLORTERM", "truecolor", 1)
                setenv("TERM_PROGRAM", "RDev", 1)
                if !cwd.isEmpty { _ = cwd.withCString { chdir($0) } }
                var args: [UnsafeMutablePointer<CChar>?] = [strdup(shellPath)]
                if !command.isEmpty { args.append(strdup("-c")); args.append(strdup(command)) }
                args.append(nil)
                args.withUnsafeBufferPointer { buf in _ = execv(shellPath, buf.baseAddress) }
                _exit(127)
            }
            if pid < 0 {
                sendText(ws, "{\"type\":\"close\",\"sessionId\":\"\(jsonEscape(id))\",\"error\":\"pty start failed\"}")
                return
            }
            session = TermSession(id: id, inFd: master, outFd: master, errFd: -1, isPty: true, pid: pid)
        } else {
            let sftpServer = subsystem == "sftp" ? findSftpServer() : nil
            if subsystem == "sftp" && sftpServer == nil {
                sendText(ws, "{\"type\":\"close\",\"sessionId\":\"\(jsonEscape(id))\",\"error\":\"sftp-server not found\"}")
                return
            }
            guard let (inR, inW) = makePipePair(), let (outR, outW) = makePipePair(), let (errR, errW) = makePipePair() else {
                sendText(ws, "{\"type\":\"close\",\"sessionId\":\"\(jsonEscape(id))\",\"error\":\"exec pipe failed\"}")
                return
            }
            setenv("TERM", term, 1)
            setenv("COLORTERM", "truecolor", 1)
            setenv("TERM_PROGRAM", "RDev", 1)
            var actions: posix_spawn_file_actions_t? = nil
            posix_spawn_file_actions_init(&actions)
            posix_spawn_file_actions_adddup2(&actions, inR, 0)
            posix_spawn_file_actions_adddup2(&actions, outW, 1)
            posix_spawn_file_actions_adddup2(&actions, errW, 2)
            posix_spawn_file_actions_addclose(&actions, inR)
            posix_spawn_file_actions_addclose(&actions, inW)
            posix_spawn_file_actions_addclose(&actions, outR)
            posix_spawn_file_actions_addclose(&actions, outW)
            posix_spawn_file_actions_addclose(&actions, errR)
            posix_spawn_file_actions_addclose(&actions, errW)
            if !cwd.isEmpty { _ = cwd.withCString { posix_spawn_file_actions_addchdir_np(&actions, $0) } }
            let execPath = sftpServer ?? shellPath
            var argv: [UnsafeMutablePointer<CChar>?]
            if sftpServer != nil {
                argv = [strdup(execPath), nil]
            } else {
                argv = [strdup(shellPath), strdup("-c"), strdup(command), nil]
            }
            var envp: [UnsafeMutablePointer<CChar>?] = ProcessInfo.processInfo.environment.map {
                strdup("\($0.key)=\($0.value)")
            }
            envp.append(nil)
            var pid: pid_t = 0
            let rc = argv.withUnsafeBufferPointer { av in
                envp.withUnsafeBufferPointer { ev in
                    execPath.withCString { sp in
                        posix_spawn(&pid, sp, &actions, nil, av.baseAddress, ev.baseAddress)
                    }
                }
            }
            posix_spawn_file_actions_destroy(&actions)
            if gDebug && subsystem == "sftp" { logLine("sftp spawn rc=\(rc) path=\(execPath)") }
            if rc != 0 {
                close(inR); close(inW); close(outR); close(outW); close(errR); close(errW)
                sendText(ws, "{\"type\":\"close\",\"sessionId\":\"\(jsonEscape(id))\",\"error\":\"exec start failed\"}")
                return
            }
            close(inR); close(outW); close(errW)
            session = TermSession(id: id, inFd: inW, outFd: outR, errFd: errR, isPty: false, pid: pid)
        }
        let pid = session.pid
        lock.lock(); terms[id] = session; lock.unlock()
        DispatchQueue.global().async {
            var buf = [UInt8](repeating: 0, count: 16384)
            if session.isPty {
                while true {
                    let n = buf.withUnsafeMutableBytes { read(session.outFd, $0.baseAddress, 16384) }
                    if n > 0 { sendBinary(ws, 0x01, id, Data(buf[0..<n])); continue }
                    if n < 0 && errno == EINTR { continue }
                    break
                }
            } else {
                var ofd = session.outFd, efd = session.errFd
                while ofd >= 0 || efd >= 0 {
                    var pfds: [pollfd] = []
                    if ofd >= 0 { pfds.append(pollfd(fd: ofd, events: Int16(POLLIN), revents: 0)) }
                    if efd >= 0 { pfds.append(pollfd(fd: efd, events: Int16(POLLIN), revents: 0)) }
                    let rc = pfds.withUnsafeMutableBufferPointer { poll($0.baseAddress, nfds_t($0.count), 500) }
                    if rc < 0 { if errno == EINTR { continue }; break }
                    if rc == 0 { continue }
                    for i in 0..<pfds.count {
                        if pfds[i].revents & Int16(POLLIN | POLLHUP | POLLERR) == 0 { continue }
                        let fd = pfds[i].fd
                        let n = buf.withUnsafeMutableBytes { read(fd, $0.baseAddress, 16384) }
                        if n > 0 {
                            sendBinary(ws, fd == efd ? 0x02 : 0x01, id, Data(buf[0..<n]))
                            continue
                        }
                        if n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) { continue }
                        if fd == ofd { ofd = -1 } else if fd == efd { efd = -1 }
                    }
                }
            }
            var status: Int32 = 0
            _ = waitpid(pid, &status, 0)
            let code: Int32 = (status & 0x7f) == 0 ? (status >> 8) & 0xff : 128 + (status & 0x7f)
            sendText(ws, "{\"type\":\"exit_code\",\"sessionId\":\"\(jsonEscape(id))\",\"exitCode\":\(code)}")
            sendText(ws, "{\"type\":\"close\",\"sessionId\":\"\(jsonEscape(id))\"}")
            self.lock.lock()
            self.terms.removeValue(forKey: id)
            self.lock.unlock()
            if session.isPty {
                close(session.outFd)
            } else {
                if session.inFd >= 0 { close(session.inFd) }
                close(session.outFd)
                close(session.errFd)
            }
        }
    }

    func terminalInput(_ id: String, _ data: Data) {
        lock.lock(); let s = terms[id]; lock.unlock()
        guard let s = s, s.inFd >= 0 else { return }
        data.withUnsafeBytes { p in _ = write(s.inFd, p.baseAddress, data.count) }
    }

    func terminalResize(_ id: String, _ rows: Int, _ cols: Int) {
        lock.lock(); let s = terms[id]; lock.unlock()
        guard let s = s, s.isPty else { return }
        var win = winsize(ws_row: UInt16(max(1, rows)), ws_col: UInt16(max(1, cols)), ws_xpixel: 0, ws_ypixel: 0)
        _ = ioctl(s.inFd, TIOCSWINSZ, &win)
    }

    func terminalClose(_ id: String) {
        lock.lock(); let s = terms[id]; lock.unlock()
        if let s = s { _ = kill(s.pid, SIGHUP) }
    }

    func terminalStdinClose(_ id: String) {
        lock.lock(); let s = terms[id]; lock.unlock()
        guard let s = s, s.isPty == false, s.inFd >= 0 else { return }
        close(s.inFd)
        lock.lock(); s.inFd = -1; lock.unlock()
    }

    func handleFileList(_ ws: WS, _ root: [String: Any]) {
        let req = root["requestId"] as? String ?? ""
        let rawPath = root["path"] as? String ?? ""
        let path = rawPath.isEmpty ? NSHomeDirectory() : rawPath
        let offset = max(0, i64(root, "offset", 0))
        let limit = max(1, min(2000, i64(root, "size", 200)))
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: path) else {
            sendText(ws, "{\"type\":\"file_list_result\",\"requestId\":\"\(jsonEscape(req))\",\"path\":\"\(jsonEscape(path))\",\"error\":\"cannot list directory\"}")
            return
        }
        struct Entry { let name: String; let path: String; let isDir: Bool; let size: Int64; let mod: String }
        let iso = ISO8601DateFormatter()
        iso.formatOptions = [.withInternetDateTime]
        var entries: [Entry] = []
        for name in names {
            let full = path.hasSuffix("/") ? path + name : path + "/" + name
            guard let attrs = try? fm.attributesOfItem(atPath: full) else { continue }
            let type = attrs[.type] as? FileAttributeType
            let isDir = type == .typeDirectory
            let size = (attrs[.size] as? NSNumber)?.int64Value ?? 0
            let mod = (attrs[.modificationDate] as? Date).map { iso.string(from: $0) } ?? "1970-01-01T00:00:00Z"
            entries.append(Entry(name: name, path: full, isDir: isDir, size: size, mod: mod))
        }
        entries.sort { a, b in
            if a.isDir != b.isDir { return a.isDir && !b.isDir }
            let c = a.name.caseInsensitiveCompare(b.name)
            return c == .orderedSame ? a.name < b.name : c == .orderedAscending
        }
        let start = Int(min(offset, Int64(entries.count)))
        let end = Int(min(Int64(start) + limit, Int64(entries.count)))
        let parent = (path as NSString).deletingLastPathComponent
        var out = "{\"type\":\"file_list_result\",\"requestId\":\"\(jsonEscape(req))\",\"path\":\"\(jsonEscape(path))\",\"parentPath\":\"\(jsonEscape(parent.isEmpty ? "." : parent))\",\"homePath\":\"\(jsonEscape(NSHomeDirectory()))\",\"offset\":\(offset),\"size\":\(limit),\"fileMode\":\(entries.count),\"truncated\":\(end < entries.count ? "true" : "false"),\"entries\":["
        for i in start..<end {
            if i != start { out += "," }
            let e = entries[i]
            out += "{\"name\":\"\(jsonEscape(e.name))\",\"path\":\"\(jsonEscape(e.path))\",\"isDir\":\(e.isDir ? "true" : "false"),\"size\":\(e.size),\"modTime\":\"\(e.mod)\"}"
        }
        out += "]}"
        sendText(ws, out)
    }

    func fileResult(_ ws: WS, _ type: String, _ root: [String: Any], _ path: String, _ ok: Bool, _ err: String = "") {
        let req = root["requestId"] as? String ?? ""
        var out = "{\"type\":\"\(type)\",\"requestId\":\"\(jsonEscape(req))\",\"path\":\"\(jsonEscape(path))\",\"success\":\(ok ? "true" : "false")"
        if !ok { out += ",\"error\":\"\(jsonEscape(err))\"}" } else { out += "}" }
        sendText(ws, out)
    }

    func fileMutation(_ ws: WS, _ root: [String: Any], _ type: String) {
        var path = root["path"] as? String ?? ""
        if path.isEmpty && (type == "file_create" || type == "file_mkdir") {
            let parent = root["parentPath"] as? String ?? ""
            let name = root["name"] as? String ?? ""
            if !parent.isEmpty && !name.isEmpty { path = parent + "/" + name }
        }
        let resultType: String
        switch type {
        case "file_mkdir": resultType = "file_mkdir_result"
        case "file_delete": resultType = "file_delete_result"
        case "file_rename", "file_rename_directory": resultType = "file_rename_result"
        default: resultType = "file_create_result"
        }
        if path.isEmpty { fileResult(ws, resultType, root, path, false, "path is required"); return }
        var ok = false
        var err = ""
        let fm = FileManager.default
        if type == "file_create" {
            let parent = (path as NSString).deletingLastPathComponent
            if !parent.isEmpty { try? fm.createDirectory(atPath: parent, withIntermediateDirectories: true) }
            let fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0o644)
            if fd >= 0 { ok = true; close(fd) } else { err = String(cString: strerror(errno)) }
        } else if type == "file_mkdir" {
            do { try fm.createDirectory(atPath: path, withIntermediateDirectories: true); ok = true }
            catch { err = error.localizedDescription }
        } else if type == "file_delete" {
            do { try fm.removeItem(atPath: path); ok = true } catch { err = error.localizedDescription }
        } else {
            let from = root["data"] as? String ?? ""
            let to = root["filePath"] as? String ?? ""
            if from.isEmpty || to.isEmpty { err = "source and destination are required" }
            else if fm.fileExists(atPath: to) { err = "destination already exists" }
            else {
                do { try fm.moveItem(atPath: from, toPath: to); ok = true } catch { err = error.localizedDescription }
            }
        }
        fileResult(ws, resultType, root, path, ok, err)
    }

    func uploadStart(_ ws: WS, _ root: [String: Any]) {
        let task = root["taskId"] as? String ?? ""
        var path = root["path"] as? String ?? ""
        if path.isEmpty {
            let parent = root["parentPath"] as? String ?? ""
            let name = root["name"] as? String ?? ""
            if !parent.isEmpty && !name.isEmpty { path = parent + "/" + name }
        }
        let size = i64(root, "size", -1)
        let sha = root["sha256"] as? String ?? ""
        if task.isEmpty { return }
        if path.isEmpty || size < 0 || sha.count != 64 {
            sendTransferError(ws, task, path, "invalid upload request"); return
        }
        let fm = FileManager.default
        let parent = (path as NSString).deletingLastPathComponent
        if !parent.isEmpty { try? fm.createDirectory(atPath: parent, withIntermediateDirectories: true) }
        let part = path + ".rdevpart"
        if !fm.fileExists(atPath: part) { fm.createFile(atPath: part, contents: nil) }
        guard let fh = FileHandle(forUpdatingAtPath: part) else { sendTransferError(ws, task, path, "cannot open upload partial"); return }
        do {
            if boolValue(root, "restart") { try fh.truncate(atOffset: 0) }
            var offset = Int64(try fh.seekToEnd())
            if offset > size { try fh.truncate(atOffset: 0); offset = 0 }
            guard let prefix = sha256File(fh, limit: offset) else { throw NSError(domain: "hash", code: 1) }
            try fh.seek(toOffset: UInt64(offset))
            let up = Upload(id: task, path: path, part: part, handle: fh, offset: offset, size: size, sha: sha)
            lock.lock(); uploads[task] = up; lock.unlock()
            sendText(ws, "{\"type\":\"file_upload_ready\",\"taskId\":\"\(jsonEscape(task))\",\"path\":\"\(jsonEscape(path))\",\"offset\":\(offset),\"size\":\(size),\"sha256\":\"\(jsonEscape(sha))\",\"prefixSha256\":\"\(prefix)\"}")
        } catch {
            try? fh.close()
            sendTransferError(ws, task, path, "upload start failed")
        }
    }

    func uploadChunk(_ ws: WS, _ task: String, _ offset: Int64, _ data: Data) {
        lock.lock(); let up = uploads[task]; lock.unlock()
        guard let up = up, offset == up.offset, offset >= 0, Int64(data.count) <= up.size - up.offset else {
            lock.lock(); uploads.removeValue(forKey: task); lock.unlock()
            sendTransferError(ws, task, up?.path ?? "", "unexpected upload offset"); return
        }
        do {
            try up.handle.seek(toOffset: UInt64(offset))
            try up.handle.write(contentsOf: data)
            up.offset += Int64(data.count)
            sendBinaryOffset(ws, 0x21, task, up.offset, Data())
        } catch {
            lock.lock(); uploads.removeValue(forKey: task); lock.unlock()
            sendTransferError(ws, task, up.path, "upload write failed")
        }
    }

    func uploadEnd(_ ws: WS, _ root: [String: Any]) {
        let task = root["taskId"] as? String ?? ""
        lock.lock(); let up = uploads.removeValue(forKey: task); lock.unlock()
        guard let up = up else { sendTransferError(ws, task, root["path"] as? String ?? "", "upload not found"); return }
        do {
            let actualSize = Int64(try up.handle.seekToEnd())
            guard let actual = sha256File(up.handle, limit: up.size), up.offset == up.size, actualSize == up.size, actual.caseInsensitiveCompare(up.sha) == .orderedSame else {
                try? up.handle.close(); sendTransferError(ws, task, up.path, "upload size or SHA-256 mismatch"); return
            }
            try up.handle.synchronize()
            try up.handle.close()
            if FileManager.default.fileExists(atPath: up.path) { try FileManager.default.removeItem(atPath: up.path) }
            try FileManager.default.moveItem(atPath: up.part, toPath: up.path)
            sendText(ws, "{\"type\":\"file_transfer_end\",\"taskId\":\"\(jsonEscape(task))\",\"path\":\"\(jsonEscape(up.path))\",\"size\":\(up.size),\"sha256\":\"\(actual)\",\"success\":true}")
        } catch {
            try? up.handle.close()
            sendTransferError(ws, task, up.path, "upload finalize failed")
        }
    }

    func download(_ ws: WS, _ root: [String: Any]) {
        DispatchQueue.global().async { self.downloadSync(ws, root) }
    }

    func downloadSync(_ ws: WS, _ root: [String: Any]) {
        let task = root["taskId"] as? String ?? ""
        let path = root["path"] as? String ?? ""
        if task.isEmpty || path.isEmpty { return }
        guard let fh = FileHandle(forReadingAtPath: path) else { sendTransferError(ws, task, path, "open failed"); return }
        defer { try? fh.close() }
        let size = Int64((try? fh.seekToEnd()) ?? 0)
        var offset = i64(root, "offset", 0)
        let length = i64(root, "length", 0)
        if offset < 0 || offset > size { offset = 0 }
        let available = size - offset
        let readLen = (length > 0 && length < available) ? length : available
        guard let digest = sha256File(fh, limit: -1) else { sendTransferError(ws, task, path, "cannot hash download source"); return }
        let expected = root["sha256"] as? String ?? ""
        if !expected.isEmpty && expected.count == 64 && expected.caseInsensitiveCompare(digest) != .orderedSame {
            sendTransferError(ws, task, path, "download source SHA-256 changed"); return
        }
        let attrs = try? FileManager.default.attributesOfItem(atPath: path)
        let iso = ISO8601DateFormatter(); iso.formatOptions = [.withInternetDateTime]
        let mod = (attrs?[.modificationDate] as? Date).map { iso.string(from: $0) } ?? "1970-01-01T00:00:00Z"
        let name = (path as NSString).lastPathComponent
        sendText(ws, "{\"type\":\"file_download_start\",\"taskId\":\"\(jsonEscape(task))\",\"path\":\"\(jsonEscape(path))\",\"name\":\"\(jsonEscape(name))\",\"size\":\(size),\"sha256\":\"\(digest)\",\"offset\":\(offset),\"length\":\(readLen),\"modTime\":\"\(mod)\"}")
        do {
            try fh.seek(toOffset: UInt64(offset))
            var sent: Int64 = 0
            while sent < readLen {
                let want = Int(min(512 * 1024, readLen - sent))
                guard let data = try fh.read(upToCount: want), !data.isEmpty else {
                    sendTransferError(ws, task, path, "file changed during download"); return
                }
                guard sendBinaryOffset(ws, 0x22, task, offset + sent, data) else { return }
                sent += Int64(data.count)
            }
            sendBinaryOffset(ws, 0x23, task, offset + sent, Data())
            sendText(ws, "{\"type\":\"file_transfer_end\",\"taskId\":\"\(jsonEscape(task))\",\"path\":\"\(jsonEscape(path))\",\"size\":\(size),\"sha256\":\"\(digest)\",\"offset\":\(offset + sent),\"success\":true}")
        } catch {
            sendTransferError(ws, task, path, "download read failed")
        }
    }

    func dialTCP(_ host: String, _ port: Int) -> Int32 {
        var hints = addrinfo()
        hints.ai_family = AF_UNSPEC
        hints.ai_socktype = SOCK_STREAM
        var res: UnsafeMutablePointer<addrinfo>?
        let rc = host.withCString { h in
            String(port).withCString { p in
                getaddrinfo(h, p, &hints, &res)
            }
        }
        if rc != 0 { return -1 }
        var out: Int32 = -1
        var p = res
        while let cur = p {
            let ai = cur.pointee
            let fd = socket(ai.ai_family, ai.ai_socktype, ai.ai_protocol)
            if fd >= 0 {
                if connect(fd, ai.ai_addr, ai.ai_addrlen) == 0 {
                    out = fd
                    break
                }
                close(fd)
            }
            p = ai.ai_next
        }
        if let r = res { freeaddrinfo(r) }
        return out
    }

    func startForwardReader(_ ws: WS, _ f: ForwardState) {
        lock.lock()
        if f.started || f.closed { lock.unlock(); return }
        f.started = true
        lock.unlock()
        DispatchQueue.global().async {
            var buf = [UInt8](repeating: 0, count: 32768)
            while true {
                let n = buf.withUnsafeMutableBytes { recv(f.fd, $0.baseAddress, 32768, 0) }
                if n > 0 {
                    sendBinary(ws, 0x03, f.id, Data(buf[0..<n]))
                    continue
                }
                if n < 0 && errno == EINTR { continue }
                break
            }
            sendText(ws, "{\"type\":\"tcp_close\",\"forwardId\":\"\(jsonEscape(f.id))\"}")
            self.lock.lock()
            if !f.closed { f.closed = true; _ = Darwin.shutdown(f.fd, SHUT_RDWR) }
            self.lock.unlock()
            close(f.fd)
        }
    }

    func handleTCPConnect(_ ws: WS, _ root: [String: Any]) {
        let id = root["forwardId"] as? String ?? ""
        let host = root["host"] as? String ?? ""
        let port = Int(i64(root, "port", 0))
        if id.isEmpty || host.isEmpty || port <= 0 || port > 65535 { return }
        lock.lock()
        let dup = forwards[id] != nil
        lock.unlock()
        if dup { sendText(ws, "{\"type\":\"tcp_fail\",\"forwardId\":\"\(jsonEscape(id))\",\"error\":\"duplicate forward\"}"); return }
        let fd = dialTCP(host, port)
        if fd < 0 {
            sendText(ws, "{\"type\":\"tcp_fail\",\"forwardId\":\"\(jsonEscape(id))\",\"error\":\"tcp connect failed\"}")
            return
        }
        let f = ForwardState(id: id, fd: fd)
        lock.lock(); forwards[id] = f; lock.unlock()
        sendText(ws, "{\"type\":\"tcp_open\",\"forwardId\":\"\(jsonEscape(id))\"}")
        startForwardReader(ws, f)
    }

    func handleTCPListen(_ ws: WS, _ root: [String: Any]) {
        let id = root["listenId"] as? String ?? ""
        let host = root["host"] as? String ?? ""
        let port = Int(i64(root, "port", 0))
        if id.isEmpty { return }
        var hints = addrinfo()
        hints.ai_family = AF_UNSPEC
        hints.ai_socktype = SOCK_STREAM
        hints.ai_flags = AI_PASSIVE
        var res: UnsafeMutablePointer<addrinfo>?
        let bindHost = host.isEmpty ? "0.0.0.0" : (host == "localhost" ? "127.0.0.1" : host)
        let rc = bindHost.withCString { h in
            String(port > 0 ? port : 0).withCString { p in
                getaddrinfo(h, p, &hints, &res)
            }
        }
        if rc != 0 { sendText(ws, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"\(jsonEscape(id))\",\"error\":\"bind failed\"}"); return }
        var out: Int32 = -1
        var p = res
        while let cur = p {
            let ai = cur.pointee
            let fd = socket(ai.ai_family, ai.ai_socktype, ai.ai_protocol)
            if fd >= 0 {
                var yes: Int32 = 1
                setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
                if bind(fd, ai.ai_addr, ai.ai_addrlen) == 0 && listen(fd, 16) == 0 {
                    out = fd
                    break
                }
                close(fd)
            }
            p = ai.ai_next
        }
        if let r = res { freeaddrinfo(r) }
        if out < 0 {
            sendText(ws, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"\(jsonEscape(id))\",\"error\":\"bind failed\"}")
            return
        }
        var ss = sockaddr_storage()
        var slen = socklen_t(MemoryLayout<sockaddr_storage>.size)
        withUnsafeMutablePointer(to: &ss) { ptr in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { _ = getsockname(out, $0, &slen) }
        }
        var bound = 0
        withUnsafePointer(to: &ss) { ptr in
            ptr.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { sin in
                if sin.pointee.sin_family == sa_family_t(AF_INET) { bound = Int(UInt16(bigEndian: sin.pointee.sin_port)) }
            }
            ptr.withMemoryRebound(to: sockaddr_in6.self, capacity: 1) { sin6 in
                if sin6.pointee.sin6_family == sa_family_t(AF_INET6) { bound = Int(UInt16(bigEndian: sin6.pointee.sin6_port)) }
            }
        }
        let l = ListenerState(id: id, fd: out)
        lock.lock(); listeners[id] = l; lock.unlock()
        sendText(ws, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"\(jsonEscape(id))\",\"port\":\(bound)}")
        DispatchQueue.global().async {
            while true {
                var ss = sockaddr_storage()
                var slen = socklen_t(MemoryLayout<sockaddr_storage>.size)
                let cfd = withUnsafeMutablePointer(to: &ss) { ptr in
                    ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { accept(out, $0, &slen) }
                }
                if cfd < 0 { if errno == EINTR { continue }; break }
                let fid = "cf-\(Int64(Date().timeIntervalSince1970 * 1000000))-\(Int.random(in: 0..<100000))"
                let f = ForwardState(id: fid, fd: cfd)
                self.lock.lock(); self.forwards[fid] = f; self.lock.unlock()
                var source = "0.0.0.0:0"
                withUnsafePointer(to: &ss) { ptr in
                    ptr.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { sin in
                        if sin.pointee.sin_family == sa_family_t(AF_INET) {
                            var addr = sin.pointee.sin_addr
                            var ip = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
                            if inet_ntop(AF_INET, &addr, &ip, socklen_t(INET_ADDRSTRLEN)) != nil {
                                source = String(cString: ip) + ":" + String(Int(UInt16(bigEndian: sin.pointee.sin_port)))
                            }
                        }
                    }
                }
                sendText(ws, "{\"type\":\"tcp_accept\",\"listenId\":\"\(jsonEscape(id))\",\"forwardId\":\"\(jsonEscape(fid))\",\"sourceAddr\":\"\(jsonEscape(source))\"}")
            }
        }
    }

    func handleTCPOpen(_ ws: WS, _ root: [String: Any]) {
        let id = root["forwardId"] as? String ?? ""
        lock.lock(); let f = forwards[id]; lock.unlock()
        if let f = f { startForwardReader(ws, f) }
    }

    func handleTCPClose(_ root: [String: Any]) {
        let listenID = root["listenId"] as? String ?? ""
        if !listenID.isEmpty {
            lock.lock(); let l = listeners[listenID]; lock.unlock()
            if let l = l {
                l.closed = true
                _ = Darwin.shutdown(l.fd, SHUT_RDWR)
                close(l.fd)
            }
            return
        }
        let id = root["forwardId"] as? String ?? ""
        lock.lock(); let f = forwards[id]; lock.unlock()
        if let f = f, !f.closed {
            f.closed = true
            _ = Darwin.shutdown(f.fd, SHUT_RDWR)
        }
    }

    func handleTCPData(_ id: String, _ data: Data) {
        lock.lock(); let f = forwards[id]; lock.unlock()
        guard let f = f, !f.closed else { return }
        _ = sendSocket(f.fd, data)
    }

    func closeAllForwards() {
        lock.lock()
        let fs = Array(forwards.values)
        let ls = Array(listeners.values)
        forwards.removeAll()
        listeners.removeAll()
        lock.unlock()
        for f in fs where !f.closed {
            f.closed = true
            _ = Darwin.shutdown(f.fd, SHUT_RDWR)
            close(f.fd)
        }
        for l in ls where !l.closed {
            l.closed = true
            _ = Darwin.shutdown(l.fd, SHUT_RDWR)
            close(l.fd)
        }
    }

    func selectHTTPOrWSBase(_ raw: String) -> String? {
        var best: String? = nil
        var bestPrio = 0
        for rawPart in raw.split(separator: ",") {
            var part = rawPart.trimmingCharacters(in: .whitespacesAndNewlines)
            if part.isEmpty { continue }
            while part.hasSuffix("/") { part.removeLast() }
            let lower = part.lowercased()
            let prio: Int
            if lower.hasPrefix("wss://") || lower.hasPrefix("https://") { prio = 3 }
            else if lower.hasPrefix("ws://") || lower.hasPrefix("http://") { prio = 2 }
            else if lower.hasPrefix("tcp://") || lower.hasPrefix("kcp://") || lower.hasPrefix("udp://") { prio = 0 }
            else if !lower.contains("://") { prio = 1 }
            else { prio = 0 }
            if prio > bestPrio {
                bestPrio = prio
                best = part
            }
        }
        return best
    }

    func updateBaseURL(_ override: String?) -> String? {
        let raw = (override?.isEmpty == false ? override! : server).trimmingCharacters(in: .whitespacesAndNewlines)
        guard let src = selectHTTPOrWSBase(raw) else { return nil }
        let lower = src.lowercased()
        var rest: String
        var scheme: String
        if lower.hasPrefix("wss://") { rest = String(src.dropFirst(6)); scheme = "https://" }
        else if lower.hasPrefix("ws://") { rest = String(src.dropFirst(5)); scheme = "http://" }
        else if lower.hasPrefix("https://") { rest = String(src.dropFirst(8)); scheme = "https://" }
        else if lower.hasPrefix("http://") { rest = String(src.dropFirst(7)); scheme = "http://" }
        else { return nil }
        if let slash = rest.firstIndex(where: { $0 == "/" || $0 == "?" }) { rest = String(rest[..<slash]) }
        return rest.isEmpty ? nil : scheme + rest
    }

    func httpGet(_ urlString: String) async -> Data? {
        guard let url = URL(string: urlString) else { return nil }
        do {
            var request = URLRequest(url: url)
            request.timeoutInterval = 180
            request.setValue("rdev-native-updater", forHTTPHeaderField: "User-Agent")
            let (data, response) = try await URLSession.shared.data(for: request)
            guard let http = response as? HTTPURLResponse, (200...299).contains(http.statusCode), !data.isEmpty else { return nil }
            return data
        } catch {
            if gDebug { logLine("update GET failed: \(error)") }
            return nil
        }
    }

    func versionNewer(_ latest: String, _ current: String) -> Bool {
        func parts(_ v: String) -> [Int] {
            var s = v.trimmingCharacters(in: .whitespacesAndNewlines)
            if let slash = s.lastIndex(of: "/") { s = String(s[s.index(after: slash)...]) }
            if s.hasPrefix("v") { s.removeFirst() }
            let head = s.split(whereSeparator: { !$0.isNumber && $0 != "." }).first.map(String.init) ?? "0"
            let nums = head.split(separator: ".").map { Int($0) ?? 0 }
            return (0..<3).map { $0 < nums.count ? nums[$0] : 0 }
        }
        let a = parts(latest), b = parts(current)
        for i in 0..<3 where a[i] != b[i] { return a[i] > b[i] }
        return false
    }

    func sendUpdateResult(_ ws: WS, _ requestID: String, _ status: String, _ target: String, _ message: String, _ flavor: String = "") {
        let flavorField = flavor.isEmpty ? "" : ",\"targetFlavor\":\"\(jsonEscape(flavor))\""
        sendText(ws, "{\"type\":\"client_update_result\",\"requestId\":\"\(jsonEscape(requestID))\",\"clientUpdateResult\":{\"status\":\"\(jsonEscape(status))\",\"currentVersion\":\"\(jsonEscape(VERSION))\",\"targetVersion\":\"\(jsonEscape(target))\"\(flavorField),\"message\":\"\(jsonEscape(message))\"}}")
    }

    func preflightBinary(_ binURL: URL) -> String? {
        let proc = Process()
        proc.executableURL = binURL
        proc.arguments = ["--version"]
        proc.currentDirectoryURL = binURL.deletingLastPathComponent()
        let pipe = Pipe()
        proc.standardOutput = pipe
        proc.standardError = pipe
        do {
            try proc.run()
        } catch {
            return "pre-flight spawn failed: \(error.localizedDescription)"
        }
        let deadline = Date().addingTimeInterval(10)
        while proc.isRunning && Date() < deadline {
            usleep(50_000)
        }
        if proc.isRunning {
            proc.terminate()
            return "pre-flight check timed out"
        }
        let outData = pipe.fileHandleForReading.readDataToEndOfFile()
        if proc.terminationStatus == 0 { return nil }
        let text = String(data: outData, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        if !text.isEmpty {
            return "pre-flight failed (exit \(proc.terminationStatus)): \(String(text.prefix(240)))"
        }
        return "pre-flight failed (exit \(proc.terminationStatus))"
    }

    func resolveInstallExecutablePath() -> URL {
        let fm = FileManager.default
        let current = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath()
        if fm.fileExists(atPath: current.path), fm.isWritableFile(atPath: current.deletingLastPathComponent().path) {
            return current
        }
        let support = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? fm.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support")
        let dir = support.appendingPathComponent("rdev/bin")
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("rdev-client")
    }

    func canonicalRestartArgs(_ exePath: String) -> [String] {
        var out = [exePath, "--server", server]
        if !clientID.isEmpty { out += ["--id", clientID] }
        if !password.isEmpty { out += ["--password", password] }
        if !displayName.isEmpty { out += ["--display-name", displayName] }
        if !shell.isEmpty { out += ["--shell", shell] }
        return out
    }

    func handleClientUpdate(_ ws: WS, _ root: [String: Any]) {
        let requestID = root["requestId"] as? String ?? ""
        let target = root["updateTarget"] as? String ?? ""
        let rawFlavor = (root["updateFlavor"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        let serverOverride = root["updateServerUrl"] as? String ?? ""
        Task.detached {
            guard let base = self.updateBaseURL(serverOverride) else {
                self.sendUpdateResult(ws, requestID, "error", target, "missing update server URL", rawFlavor)
                return
            }
            var machine = utsname()
            uname(&machine)
            let archRaw = withUnsafePointer(to: &machine.machine) {
                $0.withMemoryRebound(to: CChar.self, capacity: 256) { String(cString: $0) }
            }
            let arch = archRaw == "arm64" ? "arm64" : (archRaw == "x86_64" ? "amd64" : archRaw)
            let flavor: String
            switch rawFlavor {
            case "", "nx", "native", "tailremote": flavor = "nx"
            case "go", "client": flavor = "go"
            case "rust", "rs": flavor = "rust"
            default:
                self.sendUpdateResult(ws, requestID, "unsupported", target, "unsupported client flavor: \(rawFlavor)", rawFlavor)
                return
            }
            let flavorSwitch = flavor != "nx"
            let asset: String
            let isArchive: Bool
            switch flavor {
            case "go":
                asset = "rdev-client-darwin-\(arch)"
                isArchive = false
            case "rust":
                asset = "rdev-client-rs-darwin-\(arch).tar.gz"
                isArchive = true
            default:
                asset = "rdev-native-darwin-\(arch)"
                isArchive = false
            }
            var tag = target
            if tag.isEmpty || tag == "latest" {
                guard let body = await self.httpGet("\(base)/api/release/latest?asset=\(asset)"),
                      let doc = try? JSONSerialization.jsonObject(with: body) as? [String: Any],
                      let t = doc["tag"] as? String, !t.isEmpty else {
                    self.sendUpdateResult(ws, requestID, "error", tag, "release lookup failed", flavor)
                    return
                }
                tag = t
            }
            if !flavorSwitch && !self.versionNewer(tag, VERSION) {
                self.sendUpdateResult(ws, requestID, "up_to_date", tag, "already on latest version", flavor)
                return
            }
            guard let data = await self.httpGet("\(base)/download-release-proxy?asset=\(asset)&tag=\(tag)"),
                  let sigBody = await self.httpGet("\(base)/download-release-proxy?asset=\(asset).sig&tag=\(tag)") else {
                self.sendUpdateResult(ws, requestID, "error", tag, "download failed", flavor)
                return
            }
            let sigText = String(data: sigBody, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            let pubB64 = ProcessInfo.processInfo.environment["RDEV_UPDATE_PUBLIC_KEY"]?.isEmpty == false
                ? ProcessInfo.processInfo.environment["RDEV_UPDATE_PUBLIC_KEY"]!
                : "Pa4+y7+NfEePgrARhyqEUxQleTgClgUpelbvcoi77Qk="
            guard !sigText.isEmpty,
                  let pub = Data(base64Encoded: pubB64),
                  let sig = Data(base64Encoded: sigText),
                  let key = try? Curve25519.Signing.PublicKey(rawRepresentation: pub),
                  key.isValidSignature(sig, for: data) else {
                self.sendUpdateResult(ws, requestID, "error", tag, "signature verification failed", flavor)
                return
            }
            let fm = FileManager.default
            let stageDir = fm.temporaryDirectory.appendingPathComponent("rdev-switch-\(UUID().uuidString)")
            defer { try? fm.removeItem(at: stageDir) }
            let exeURL = self.resolveInstallExecutablePath()
            let exe = exeURL.path
            let tmp = exe + ".rdev-new"
            do {
                try fm.createDirectory(at: stageDir, withIntermediateDirectories: true)
                let binData: Data
                var frameworksSrc: URL? = nil
                if isArchive {
                    let archiveURL = stageDir.appendingPathComponent(asset)
                    try data.write(to: archiveURL, options: .atomic)
                    let proc = Process()
                    proc.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
                    proc.arguments = ["-xzf", archiveURL.path, "-C", stageDir.path]
                    try proc.run()
                    proc.waitUntilExit()
                    guard proc.terminationStatus == 0 else { throw NSError(domain: "update", code: 2) }
                    let pkgDirName = asset.replacingOccurrences(of: ".tar.gz", with: "")
                    let pkgDir = stageDir.appendingPathComponent(pkgDirName)
                    let binURL = pkgDir.appendingPathComponent("rdev-client-rs")
                    guard fm.fileExists(atPath: binURL.path) else { throw NSError(domain: "update", code: 3) }
                    _ = chmod(binURL.path, 0o755)
                    if let pfErr = self.preflightBinary(binURL) {
                        self.sendUpdateResult(ws, requestID, "error", tag, pfErr, flavor)
                        return
                    }
                    let fw = pkgDir.appendingPathComponent("Frameworks")
                    if fm.fileExists(atPath: fw.path) { frameworksSrc = fw }
                    binData = try Data(contentsOf: binURL)
                } else {
                    let stagedBin = stageDir.appendingPathComponent("rdev-candidate")
                    try data.write(to: stagedBin, options: .atomic)
                    _ = chmod(stagedBin.path, 0o755)
                    if let pfErr = self.preflightBinary(stagedBin) {
                        self.sendUpdateResult(ws, requestID, "error", tag, pfErr, flavor)
                        return
                    }
                    binData = data
                }
                if let fw = frameworksSrc {
                    let frameworksDst = exeURL.deletingLastPathComponent().appendingPathComponent("Frameworks")
                    try? fm.removeItem(at: frameworksDst)
                    try? fm.copyItem(at: fw, to: frameworksDst)
                }
                try binData.write(to: URL(fileURLWithPath: tmp), options: .atomic)
                _ = chmod(tmp, 0o755)
                if rename(tmp, exe) != 0 { throw NSError(domain: "update", code: 1) }
            } catch {
                try? fm.removeItem(atPath: tmp)
                self.sendUpdateResult(ws, requestID, "error", tag, "failed to replace executable: \(error.localizedDescription)", flavor)
                return
            }
            let okMsg = flavorSwitch ? "switched client to \(flavor) (\(tag)), restarting" : "update applied, restarting client"
            self.sendUpdateResult(ws, requestID, "updating", tag, okMsg, flavor)
            try? await Task.sleep(nanoseconds: 500_000_000)
            let rawArgs = flavorSwitch ? self.canonicalRestartArgs(exe) : ([exe] + Array(CommandLine.arguments.dropFirst()))
            var argv: [UnsafeMutablePointer<CChar>?] = rawArgs.map { strdup($0) }
            argv.append(nil)
            _ = exe.withCString { path in
                argv.withUnsafeBufferPointer { buf in execv(path, buf.baseAddress) }
            }
            _exit(127)
        }
    }

    func handleText(_ ws: WS, _ text: String, fromIO: Bool = false) {
        let root = parseJSON(text)
        let type = root["type"] as? String ?? ""
        switch type {
        case "new_session": startTerminal(ws, root)
        case "resize": terminalResize(root["sessionId"] as? String ?? "", Int(i64(root, "rows", 24)), Int(i64(root, "cols", 80)))
        case "close": terminalClose(root["sessionId"] as? String ?? "")
        case "stdin_close": terminalStdinClose(root["sessionId"] as? String ?? "")
        case "file_list": handleFileList(ws, root)
        case "file_create", "file_mkdir", "file_delete", "file_rename", "file_rename_directory": fileMutation(ws, root, type)
        case "file_upload_start": uploadStart(ws, root)
        case "file_upload_end": uploadEnd(ws, root)
        case "file_download_start":
            if fromIO { downloadSync(ws, root) } else { download(ws, root) }
        case "file_transfer_cancel":
            let task = root["taskId"] as? String ?? ""
            lock.lock(); let up = uploads.removeValue(forKey: task); lock.unlock()
            if let up = up { try? up.handle.close() }
        case "metrics_subscribe":
            var interval = i64(root, "metricsIntervalMs", 0)
            if interval <= 0 { interval = 15000 }
            if interval < 1000 { interval = 1000 }
            if interval > 60000 { interval = 60000 }
            lock.lock()
            telemetryIntervalMs = Int(interval)
            telemetryDetail = boolValue(root, "metricsDetail", false)
            telemetryNext = Date()
            lock.unlock()
        case "host_inspect":
            let action = root["inspectAction"] as? String ?? ""
            let requestID = root["requestId"] as? String ?? ""
            if gDebug { logLine("host_inspect action=\(action)") }
            if action == "profile" { sendTelemetry(ws, nx_telemetry_profile(telemetryCollector)) }
            let pid = Int32(exactly: i64(root, "inspectPid", 0)) ?? 0
            let message = action.withCString { actionPointer in
                requestID.withCString { requestPointer in
                    nx_telemetry_inspect(telemetryCollector, actionPointer, pid, requestPointer)
                }
            }
            sendTelemetry(ws, message)
        case "tcp_connect": handleTCPConnect(ws, root)
        case "tcp_listen": handleTCPListen(ws, root)
        case "tcp_open": handleTCPOpen(ws, root)
        case "tcp_close": handleTCPClose(root)
        case "client_update": handleClientUpdate(ws, root)
        default: break
        }
    }

    func handleBinary(_ ws: WS, _ data: Data) {
        guard data.count >= 2 else { return }
        let type = data[0]
        let idlen = Int(data[1])
        guard data.count >= 2 + idlen else { return }
        let id = String(data: data[2..<(2 + idlen)], encoding: .utf8) ?? ""
        let payload = data[(2 + idlen)...]
        if type == 0x01 {
            terminalInput(id, Data(payload))
        } else if type == 0x20, payload.count >= 8 {
            var off: UInt64 = 0
            for i in 0..<8 { off = (off << 8) | UInt64(payload[payload.startIndex + i]) }
            uploadChunk(ws, id, Int64(bitPattern: off), Data(payload.dropFirst(8)))
        } else if type == 0x24 {
            lock.lock(); let up = uploads.removeValue(forKey: id); lock.unlock()
            if let up = up { try? up.handle.close() }
        } else if type == 0x03 {
            handleTCPData(id, Data(payload))
        }
    }

    func wsURL(_ path: String, _ query: String = "") -> URL? {
        guard var base = selectHTTPOrWSBase(server) else { return nil }
        while base.last == "/" { base.removeLast() }
        let lower = base.lowercased()
        if lower.hasPrefix("http://") { base = "ws://" + base.dropFirst(7) }
        else if lower.hasPrefix("https://") { base = "wss://" + base.dropFirst(8) }
        else if !lower.hasPrefix("ws://") && !lower.hasPrefix("wss://") { base = "ws://" + base }
        let full = base + path + (query.isEmpty ? "" : "?" + query)
        return URL(string: full)
    }

    func localConnect(_ addr: String) -> Int32 {
        let parts = addr.split(separator: ":")
        guard parts.count >= 2, let port = UInt16(parts.last ?? "") else { return -1 }
        let host = parts.dropLast().joined(separator: ":")
        var sin = sockaddr_in()
        sin.sin_family = sa_family_t(AF_INET)
        sin.sin_port = port.bigEndian
        if inet_pton(AF_INET, host, &sin.sin_addr) != 1 { return -1 }
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        if fd < 0 { return -1 }
        let rc = withUnsafePointer(to: &sin) { p in
            p.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
        }
        if rc != 0 { close(fd); return -1 }
        return fd
    }

    func rewriteHeader(_ raw: Data) -> (String, Data)? {
        guard let range = raw.range(of: Data("\r\n\r\n".utf8)) else { return nil }
        let headerData = raw.subdata(in: 0..<range.lowerBound)
        let leftover = raw.subdata(in: range.upperBound..<raw.endIndex)
        guard let header = String(data: headerData, encoding: .utf8) else { return nil }
        let lines = header.components(separatedBy: "\r\n")
        var out = lines.first ?? ""
        out += "\r\n"
        var hasOrigin = false
        for line in lines.dropFirst() {
            let lower = line.lowercased()
            if lower.hasPrefix("origin:") { hasOrigin = true }
            if lower.hasPrefix("host:") || lower.hasPrefix("origin:") || lower.hasPrefix("x-forwarded-for:") ||
               lower.hasPrefix("x-tailremote-local:") || lower.hasPrefix("x-rdev-tunnel:") || lower.hasPrefix("x-rdev-token:") ||
               lower.hasPrefix("authorization:") || lower.hasPrefix("cookie:") { continue }
            out += line + "\r\n"
        }
        out += "Host: \(localAddr)\r\n"
        if hasOrigin { out += "Origin: http://\(localAddr)\r\n" }
        let key = localKey.isEmpty ? readNativeHostKey() : localKey
        if !key.isEmpty {
            out += "X-TailRemote-Local: \(key)\r\n"
            out += "X-RDev-Tunnel: 1\r\n"
        }
        out += "\r\n"
        return (out, leftover)
    }

    func sendSocket(_ fd: Int32, _ data: Data) -> Bool {
        var off = 0
        while off < data.count {
            let n = data.withUnsafeBytes { p -> Int in
                Darwin.send(fd, p.baseAddress!.advanced(by: off), data.count - off, 0)
            }
            if n > 0 { off += n; continue }
            if n < 0 && errno == EINTR { continue }
            return false
        }
        return true
    }

    func streamThread(_ s: TunnelStream) {
        var raw = Data()
        var parsed: (String, Data)? = nil
        while parsed == nil {
            s.cond.lock()
            while s.queue.isEmpty && !s.closed { s.cond.wait() }
            if s.closed { s.cond.unlock(); return }
            let chunk = s.queue.removeFirst()
            s.cond.unlock()
            raw.append(chunk)
            if raw.count > 128 * 1024 { return }
            parsed = rewriteHeader(raw)
        }
        guard let (header, leftover) = parsed else { return }
        let fd = localConnect(localAddr)
        if fd < 0 { sendTunnelFrame(s.ws, 3, s.id, Data()); return }
        s.cond.lock()
        s.fd = fd
        if s.closed { _ = Darwin.shutdown(fd, SHUT_RDWR) }
        s.cond.unlock()
        var req = Data(header.utf8); req.append(leftover)
        if !sendSocket(fd, req) { close(fd); sendTunnelFrame(s.ws, 3, s.id, Data()); return }
        DispatchQueue.global().async {
            var buf = [UInt8](repeating: 0, count: 32768)
            while true {
                let n = buf.withUnsafeMutableBytes { recv(fd, $0.baseAddress, 32768, 0) }
                if n > 0 { sendTunnelFrame(s.ws, 2, s.id, Data(buf[0..<n])); continue }
                if n < 0 && errno == EINTR { continue }
                break
            }
            s.close()
            sendTunnelFrame(s.ws, 3, s.id, Data())
        }
        while true {
            s.cond.lock()
            while s.queue.isEmpty && !s.closed { s.cond.wait() }
            if s.closed { s.cond.unlock(); break }
            let chunk = s.queue.removeFirst()
            s.cond.unlock()
            if !sendSocket(fd, chunk) { s.close(); break }
        }
        s.close()
        close(fd)
        sendTunnelFrame(s.ws, 3, s.id, Data())
    }

    func runTunnel(deviceID: String, fingerprint: String) async {
        let query = "device=\(deviceID)&deviceIdentity=\(identity)&reconnectProof=\(proof)"
        while !stopped && !Task.isCancelled {
            guard let url = wsURL("/native-desktop-tunnel", query) else { return }
            let quic = fingerprint.isEmpty ? 0 : nx_quic_open(server, fingerprint, deviceID, identity, proof)
            let ws = WS(url, quic: quic)
            var streams: [UInt64: TunnelStream] = [:]
            do {
                while !stopped && !Task.isCancelled {
                    let msg = try await ws.receive()
                    guard case .data(let data) = msg, data.count >= 9 else { continue }
                    let type = data[0]
                    let id = readBE64(data, 1)
                    let body = Data(data.dropFirst(9))
                    if type == 1 {
                        let s = TunnelStream(id: id, ws: ws)
                        streams[id] = s
                        DispatchQueue.global().async { self.streamThread(s) }
                    } else if type == 2 {
                        streams[id]?.enqueue(body)
                    } else if type == 3 {
                        streams[id]?.close()
                    }
                }
            } catch {}
            for s in streams.values { s.close() }
            ws.close()
            try? await Task.sleep(nanoseconds: 1_000_000_000)
        }
    }

    func run() async {
        logLine("starting control loop")
        if !loadIdentity() { logLine("failed to load identity"); return }
        instanceID = randomHex(16)
        var backoff = reconnectMinMs
        while !stopped {
            guard let ctrlURL = wsURL("/ws") else { sleep(1); continue }
            let ws = WS(ctrlURL)
            logLine("connecting \(ctrlURL.absoluteString)")
            let desktopRegistration = "\"nativeDesktop\":{\"supported\":true,\"backend\":\"nx\",\"version\":\"\(VERSION)\",\"platform\":\"darwin\",\"displayServer\":\"macos\"},"
            let register = "{\"type\":\"register\",\"clientId\":\"\(jsonEscape(clientID))\",\"displayName\":\"\(jsonEscape(displayName))\",\"instanceId\":\"\(instanceID)\",\"deviceIdentity\":\"\(identity)\",\"reconnectProof\":\"\(proof)\",\"clientVersion\":\"nx/\(VERSION)\",\"clientOS\":\"darwin\",\"password\":\"\(jsonEscape(password))\",\(desktopRegistration)\"fileOperations\":[\"create\",\"mkdir\",\"delete\",\"rename\",\"rename_directory\"],\"nativeIO\":true,\"nativeTelemetry\":true,\"canSelfUpdate\":true,\"canSwitchFlavor\":true}"
            ws.sendText(register)
            logLine("register sent")
            var registered = false
            var assignedID = clientID
            var fingerprint = ""
            var nativeIO = false
            var nativeTelemetry = false
            for _ in 0..<20 {
                do {
                    let msg = try await ws.receive()
                    let text: String
                    if case .string(let s) = msg { text = s } else { continue }
                    let root = parseJSON(text)
                    if (root["type"] as? String) == "register" {
                        if let cid = root["clientId"] as? String, !cid.isEmpty { assignedID = cid }
                        fingerprint = root["nativeQuicFingerprint"] as? String ?? ""
                        nativeIO = root["nativeIO"] as? Bool ?? false
                        nativeTelemetry = root["nativeTelemetry"] as? Bool ?? false
                        registered = true; break
                    }
                } catch {
                    logLine("register receive failed: \(error)")
                    break
                }
            }
            if !registered {
                logLine("registration failed; retrying")
                ws.close(); try? await Task.sleep(nanoseconds: UInt64(backoff) * 1_000_000); backoff = min(backoff * 2, reconnectMaxMs); continue
            }
            backoff = reconnectMinMs
            logLine("registered as \(clientID)")
            lock.lock()
            telemetryIntervalMs = 15000
            telemetryDetail = false
            telemetryNext = Date().addingTimeInterval(1.2)
            lock.unlock()
            sendTelemetry(ws, nx_telemetry_profile(telemetryCollector))
            if nativeIO { ws.startIO(self, assignedID, fingerprint, telemetry: nativeTelemetry) }
            let telemetryTask = Task { await self.runTelemetry(ws) }
            let tunnelTask = Task { await self.runTunnel(deviceID: assignedID, fingerprint: fingerprint) }
            while !stopped {
                do {
                    let msg = try await ws.receive()
                    switch msg {
                    case .string(let s): handleText(ws, s)
                    case .data(let d): handleBinary(ws, d)
                    @unknown default: break
                    }
                } catch {
                    break
                }
            }
            telemetryTask.cancel()
            await telemetryTask.value
            tunnelTask.cancel()
            closeAllForwards()
            ws.close()
            if stopped { break }
            try? await Task.sleep(nanoseconds: UInt64(backoff) * 1_000_000)
            backoff = min(backoff * 2, reconnectMaxMs)
        }
        nx_telemetry_stop(telemetryCollector)
    }
}

func parseDuration(_ s: String) -> Int {
    var total = 0
    var p = s[...]
    while !p.isEmpty {
        while p.first == " " { p = p.dropFirst() }
        var digits = ""
        while let c = p.first, c.isNumber { digits.append(c); p = p.dropFirst() }
        guard let v = Int(digits) else { return 0 }
        let unit: Int
        if p.hasPrefix("ms") { unit = 1; p = p.dropFirst(2) }
        else if p.hasPrefix("s") { unit = 1000; p = p.dropFirst() }
        else if p.hasPrefix("m") { unit = 60000; p = p.dropFirst() }
        else if p.hasPrefix("h") { unit = 3600000; p = p.dropFirst() }
        else { return 0 }
        total += v * unit
    }
    return total
}

func help() {
    print("""
Usage: rdev-client-nx [options]

  --server, -s URL           RDev server URL(s)
  --id, -i ID                Device ID
  --display-name NAME        Dashboard display name
  --password, -p PASSWORD    Device/SSH password
  --shell, -S SHELL          Shell for POSIX PTY
  --local-addr HOST:PORT     NX native desktop host endpoint (default 127.0.0.1:17581)
  --local-key KEY            NX native desktop host authentication key (env NX_LOCAL_KEY)
  --reconnect-min DURATION   Reconnect floor (default 1s)
  --reconnect-max DURATION   Reconnect ceiling (default 30s)
  --version, -v              Print version
  --help, -h                 Show help
""")
}

var server = ""
var clientID = ""
var password = ""
var displayName = ""
var shell = ""
var localAddr = ""
var localKey = ProcessInfo.processInfo.environment["NX_LOCAL_KEY"] ?? ProcessInfo.processInfo.environment["TAILREMOTE_LOCAL_KEY"] ?? ""
var minMs = 1000
var maxMs = 30000
var i = 1
while i < CommandLine.arguments.count {
    let a = CommandLine.arguments[i]
    func next() -> String? { if i + 1 < CommandLine.arguments.count { i += 1; return CommandLine.arguments[i] }; return nil }
    switch a {
    case "--help", "-h": help(); exit(0)
    case "--version", "-v": print("rdev-client-nx \(VERSION) (macos)"); exit(0)
    case "--server", "-s": server = next() ?? ""
    case "--id", "-i": clientID = next() ?? ""
    case "--display-name": displayName = next() ?? ""
    case "--password", "-p": password = next() ?? ""
    case "--shell", "-S": shell = next() ?? ""
    case "--local-addr": localAddr = next() ?? localAddr
    case "--local-key": localKey = next() ?? localKey
    case "--reconnect-min", "--reconnect-delay": if let v = next(), let ms = Optional(parseDuration(v)), ms > 0 { minMs = ms }
    case "--reconnect-max": if let v = next(), let ms = Optional(parseDuration(v)), ms > 0 { maxMs = ms }
    case "--auto-update", "--update-interval": _ = next()
    case "--no-gui", "--gui", "--no-auto-update", "--no-desktop", "--no-airhand", "--no-gpu-desktop-tunnel": break
    case "--ssh-port", "--instance-id", "--gpu-desktop-local", "--airhand-local", "--airhand-quic-port", "--gpu-desktop-videotoolbox": _ = next()
    case "--insecure-tls": gInsecureTLS = true
    default:
        if a.hasPrefix("--server=") { server = String(a.dropFirst("--server=".count)) }
        else if a.hasPrefix("--id=") { clientID = String(a.dropFirst("--id=".count)) }
        else if a.hasPrefix("--display-name=") { displayName = String(a.dropFirst("--display-name=".count)) }
        else if a.hasPrefix("--password=") { password = String(a.dropFirst("--password=".count)) }
        else if a.hasPrefix("--shell=") { shell = String(a.dropFirst("--shell=".count)) }
        else if a.hasPrefix("--ssh-port=") || a.hasPrefix("--gpu-desktop-") || a.hasPrefix("--airhand-") { break }
        else { fputs("Unknown option: \(a)\n", stderr); exit(1) }
    }
    i += 1
}
if server.isEmpty { server = ProcessInfo.processInfo.environment["RDEV_SERVER"] ?? "" }
if clientID.isEmpty { clientID = ProcessInfo.processInfo.environment["RDEV_ID"] ?? "" }
if displayName.isEmpty { displayName = ProcessInfo.processInfo.environment["RDEV_DISPLAY_NAME"] ?? "" }
if password.isEmpty { password = ProcessInfo.processInfo.environment["RDEV_PASSWORD"] ?? "" }
if shell.isEmpty { shell = ProcessInfo.processInfo.environment["RDEV_SHELL"] ?? "" }
if maxMs < minMs { maxMs = minMs }
if server.isEmpty { fputs("Error: --server is required\n", stderr); help(); exit(1) }
if localAddr.isEmpty { localAddr = "127.0.0.1:17581" }
func readNativeHostKey() -> String {
    let support = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
    let url = support.appending(path: "TailRemote/local.key")
    let key = (try? String(contentsOf: url, encoding: .utf8)) ?? ""
    return key.trimmingCharacters(in: .whitespacesAndNewlines)
}
if localKey.isEmpty && readNativeHostKey().isEmpty {
    fputs("Error: the native desktop host must be running with a local key\n", stderr)
    exit(1)
}
if displayName.isEmpty { displayName = ProcessInfo.processInfo.hostName }

let client = Client(server: server, id: clientID, password: password, displayName: displayName, shell: shell, localAddr: localAddr, localKey: localKey, minMs: minMs, maxMs: maxMs)
print("rdev-client-nx \(VERSION) (macos)\n  Server: \(server)\n  Local host: \(localAddr)")
fflush(stdout)
Task { await client.run() }
dispatchMain()
