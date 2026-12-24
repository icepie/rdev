import Darwin
import Foundation
import Security

enum TailscaleProxyPeer {
    private static let tailscaleCodeRequirement =
        "anchor apple generic and (certificate leaf[subject.OU] = \"W5364U7YZB\" or (certificate leaf[field.1.2.840.113635.100.6.1.9] and (identifier \"io.tailscale.ipn.macos.network-extension\" or identifier \"io.tailscale.ipn.macos\")))" as CFString
    private static let compiledTailscaleRequirement: SecRequirement? = {
        var req: SecRequirement?
        guard SecRequirementCreateWithString(tailscaleCodeRequirement, [], &req) == errSecSuccess else {
            return nil
        }
        return req
    }()
    private static let tcpStateEstablished: Int32 = 4
    private static let netstatStateLock = NSLock()
    private static var netstatEmptyOutput = false

    enum PCBLookupResult: Equatable {
        case unavailable
        case notFound
        case restrictedServerEstablished
        case found(uid_t)
    }

    enum NetstatResult: Equatable {
        case unavailable
        case output(String)
    }

    static var hasCompiledTailscaleRequirement: Bool {
        compiledTailscaleRequirement != nil
    }

    static func matchesTailscaleCodeRequirement(path: String) -> Bool {
        guard let req = compiledTailscaleRequirement else { return false }
        var staticCode: SecStaticCode?
        let url = URL(fileURLWithPath: path) as CFURL
        guard SecStaticCodeCreateWithPath(url, [], &staticCode) == errSecSuccess, let staticCode else {
            return false
        }
        return SecStaticCodeCheckValidity(staticCode, [], req) == errSecSuccess
    }

    static func isTrustedLoopbackProxy(clientIP: String, clientPort: UInt16, serverPort: UInt16) -> Bool {
        guard clientPort > 0, serverPort > 0, isLoopbackIP(clientIP) else { return false }

        return evaluateLoopbackProxy(
            clientPort: clientPort,
            serverPort: serverPort,
            currentUID: getuid(),
            pcbLookup: { lookupLoopbackClientSocket(clientPort: clientPort, serverPort: serverPort) },
            findSameUserPID: { findSameUserClientPID(clientPort: clientPort, serverPort: serverPort) },
            isSignedTailscalePID: { isSignedTailscaleProcess(pid: $0) },
            isTrustedPID: { isTrustedTailscalePID($0) },
            hasRootDaemon: { hasRunningRootTailscaleDaemon() },
            runNetstat: { runNetstatTCP() }
        )
    }

    static func evaluateLoopbackProxy(
        clientPort: UInt16,
        serverPort: UInt16,
        currentUID: uid_t,
        pcbLookup: () -> PCBLookupResult,
        findSameUserPID: () -> pid_t?,
        isSignedTailscalePID: (pid_t) -> Bool,
        isTrustedPID: (pid_t) -> Bool,
        hasRootDaemon: () -> Bool,
        runNetstat: () -> NetstatResult
    ) -> Bool {
        switch pcbLookup() {
        case .found(let socketUID):
            if socketUID == 0 {
                return hasRootDaemon()
            }
            if socketUID == currentUID {
                guard let pid = findSameUserPID() else {
                    return false
                }
                return isSignedTailscalePID(pid)
            }
            return false
        case .notFound:
            return false
        case .restrictedServerEstablished:
            if let pid = findSameUserPID() {
                return isSignedTailscalePID(pid)
            }
            switch runNetstat() {
            case .output(let output):
                guard let pid = parseNetstatEstablishedLoopbackPID(output, clientPort: clientPort, serverPort: serverPort) else {
                    return false
                }
                return isTrustedPID(pid)
            case .unavailable:
                guard hasRootDaemon(),
                      pcbLookup() == .restrictedServerEstablished else {
                    return false
                }
                if let pid = findSameUserPID() {
                    return isSignedTailscalePID(pid)
                }
                return pcbLookup() == .restrictedServerEstablished
            }
        case .unavailable:
            if let pid = findSameUserPID() {
                return isSignedTailscalePID(pid)
            }
            guard case .output(let output) = runNetstat(),
                  let pid = parseNetstatEstablishedLoopbackPID(output, clientPort: clientPort, serverPort: serverPort) else {
                return false
            }
            return isTrustedPID(pid)
        }
    }

    static func isLoopbackIP(_ raw: String) -> Bool {
        let stripped = raw.split(separator: "%", maxSplits: 1).first.map(String.init) ?? raw
        return stripped == "127.0.0.1" || stripped == "::1" || stripped.lowercased() == "::ffff:127.0.0.1"
    }

    static func parseNetstatEstablishedLoopbackPID(_ output: String, clientPort: UInt16, serverPort: UInt16) -> pid_t? {
        guard clientPort > 0, serverPort > 0 else { return nil }
        var trailingCols: Int?
        for line in output.split(whereSeparator: \.isNewline) {
            let cols = line.split(whereSeparator: { $0 == " " || $0 == "\t" })
            if trailingCols == nil {
                if let first = cols.first, first == "Proto",
                   let pidHeaderIdx = cols.firstIndex(where: { $0 == "process:pid" || $0 == "pid" }) {
                    trailingCols = cols.count - 1 - pidHeaderIdx
                }
                continue
            }
            guard let trailing = trailingCols, cols.count >= 11 + trailing else { continue }
            let proto = cols[0]
            guard proto == "tcp4" || proto == "tcp6" || proto == "tcp46" else { continue }
            guard cols[5] == "ESTABLISHED" else { continue }
            guard matchesLoopbackEndpoint(cols[3], port: clientPort),
                  matchesLoopbackEndpoint(cols[4], port: serverPort) else { continue }
            let pidTokenIdx = cols.count - trailing - 1
            guard pidTokenIdx >= 10 else { continue }
            if let pid = extractNetstatPID(cols[pidTokenIdx]) {
                return pid
            }
        }
        return nil
    }

    private static func matchesLoopbackEndpoint(_ token: Substring, port: UInt16) -> Bool {
        guard let dot = token.lastIndex(of: ".") else { return false }
        let host = token[..<dot]
        let portStr = token[token.index(after: dot)...]
        guard UInt16(portStr) == port else { return false }
        let lower = host.lowercased()
        return lower == "127.0.0.1" || lower == "::1" || lower == "::ffff:127.0.0.1" || lower == "::ffff:7f00:1"
    }

    private static func extractNetstatPID(_ token: Substring) -> pid_t? {
        let pidPart: Substring
        if let colon = token.lastIndex(of: ":") {
            pidPart = token[token.index(after: colon)...]
        } else {
            pidPart = token
        }
        guard !pidPart.isEmpty, pidPart.allSatisfy(\.isASCII), pidPart.allSatisfy(\.isNumber),
              let pid = pid_t(pidPart), pid > 0 else {
            return nil
        }
        return pid
    }

    private static func runNetstatTCP(timeout: TimeInterval = 2.0) -> NetstatResult {
        netstatStateLock.lock()
        let disabled = netstatEmptyOutput
        netstatStateLock.unlock()
        if disabled {
            return .unavailable
        }

        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/netstat")
        process.arguments = ["-anv", "-p", "tcp"]
        let stdout = Pipe()
        process.standardOutput = stdout
        process.standardError = FileHandle.nullDevice
        process.standardInput = FileHandle.nullDevice

        do {
            try process.run()
        } catch {
            return .unavailable
        }

        let sem = DispatchSemaphore(value: 0)
        var data = Data()
        DispatchQueue.global(qos: .userInitiated).async {
            data = stdout.fileHandleForReading.readDataToEndOfFile()
            sem.signal()
        }

        if sem.wait(timeout: .now() + timeout) == .timedOut {
            process.terminate()
            _ = sem.wait(timeout: .now() + 0.2)
            return .unavailable
        }
        process.waitUntilExit()
        guard process.terminationStatus == 0 else { return .unavailable }
        if data.isEmpty {
            netstatStateLock.lock()
            netstatEmptyOutput = true
            netstatStateLock.unlock()
            return .unavailable
        }
        guard let output = String(data: data, encoding: .utf8) else { return .unavailable }
        return .output(output)
    }

    static func lookupLoopbackClientSocket(clientPort: UInt16, serverPort: UInt16) -> PCBLookupResult {
        var size = 0
        guard sysctlbyname("net.inet.tcp.pcblist64", nil, &size, nil, 0) == 0, size > 48 else {
            return .unavailable
        }
        var capacity = size + size / 2
        var buffer = [UInt8](repeating: 0, count: capacity)
        guard sysctlbyname("net.inet.tcp.pcblist64", &buffer, &capacity, nil, 0) == 0, capacity > 48 else {
            return .unavailable
        }

        let myUID = getuid()
        return buffer.withUnsafeBytes { raw -> PCBLookupResult in
            let headerLen = Int(raw.loadUnaligned(fromByteOffset: 0, as: UInt32.self))
            guard headerLen >= 24, headerLen < capacity else { return .unavailable }
            var offset = headerLen
            var serverSocketEstablished = false
            var sawOtherUID = false
            while offset + 24 <= capacity {
                let entryLen = Int(raw.loadUnaligned(fromByteOffset: offset, as: UInt32.self))
                if entryLen <= 24 || offset + entryLen > capacity { break }
                if entryLen >= 472 {
                    let uid = raw.loadUnaligned(fromByteOffset: offset + 252, as: UInt32.self)
                    if uid != myUID {
                        sawOtherUID = true
                    }
                    let fport = UInt16(bigEndian: raw.loadUnaligned(fromByteOffset: offset + 20, as: UInt16.self))
                    let lport = UInt16(bigEndian: raw.loadUnaligned(fromByteOffset: offset + 22, as: UInt16.self))
                    let state = raw.loadUnaligned(fromByteOffset: offset + 292, as: Int32.self)
                    if state == tcpStateEstablished {
                        if lport == clientPort && fport == serverPort {
                            let vflag = raw.load(fromByteOffset: offset + 96, as: UInt8.self)
                            if isLoopbackPCBEntry(raw: raw, offset: offset, vflag: vflag) {
                                return .found(uid)
                            }
                        } else if lport == serverPort && fport == clientPort {
                            let vflag = raw.load(fromByteOffset: offset + 96, as: UInt8.self)
                            if isLoopbackPCBEntry(raw: raw, offset: offset, vflag: vflag) {
                                serverSocketEstablished = true
                            }
                        }
                    }
                }
                offset += entryLen
            }
            if serverSocketEstablished && !sawOtherUID {
                return .restrictedServerEstablished
            }
            return .notFound
        }
    }

    private static func isLoopbackPCBEntry(raw: UnsafeRawBufferPointer, offset: Int, vflag: UInt8) -> Bool {
        if (vflag & 0x1) != 0 {
            let laddr = UInt32(bigEndian: raw.loadUnaligned(fromByteOffset: offset + 128, as: UInt32.self))
            let faddr = UInt32(bigEndian: raw.loadUnaligned(fromByteOffset: offset + 112, as: UInt32.self))
            return laddr == INADDR_LOOPBACK && faddr == INADDR_LOOPBACK
        }
        if (vflag & 0x2) != 0 {
            return isLoopbackV6(raw: raw, offset: offset + 116) && isLoopbackV6(raw: raw, offset: offset + 100)
        }
        return false
    }

    private static func isLoopbackV6(raw: UnsafeRawBufferPointer, offset: Int) -> Bool {
        var bytes = [UInt8](repeating: 0, count: 16)
        for i in 0..<16 {
            bytes[i] = raw.load(fromByteOffset: offset + i, as: UInt8.self)
        }
        let isV6Loopback = bytes[0..<15].allSatisfy { $0 == 0 } && bytes[15] == 1
        let isV4MappedLoopback = bytes[0..<10].allSatisfy { $0 == 0 }
            && bytes[10] == 0xff && bytes[11] == 0xff
            && bytes[12] == 127 && bytes[13] == 0 && bytes[14] == 0 && bytes[15] == 1
        return isV6Loopback || isV4MappedLoopback
    }

    private static func findSameUserClientPID(clientPort: UInt16, serverPort: UInt16) -> pid_t? {
        let estimated = proc_listallpids(nil, 0)
        guard estimated > 0 else { return nil }
        var pids = [pid_t](repeating: 0, count: Int(estimated) * 2)
        let actualCount = pids.withUnsafeMutableBytes { buf in
            proc_listallpids(buf.baseAddress, Int32(buf.count))
        }
        guard actualCount > 0 else { return nil }

        let fdInfoSize = Int32(MemoryLayout<proc_fdinfo>.stride)
        let sockInfoSize = Int32(MemoryLayout<socket_fdinfo>.size)
        for i in 0..<Int(actualCount) {
            let pid = pids[i]
            guard pid > 0 else { continue }
            let fdsBytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, nil, 0)
            guard fdsBytes > 0 else { continue }
            let fdCount = Int(fdsBytes / fdInfoSize)
            var fds = [proc_fdinfo](repeating: proc_fdinfo(), count: fdCount)
            let readBytes = fds.withUnsafeMutableBytes { buf in
                proc_pidinfo(pid, PROC_PIDLISTFDS, 0, buf.baseAddress, Int32(buf.count))
            }
            guard readBytes > 0 else { continue }
            let actualFDs = Int(readBytes / fdInfoSize)
            for j in 0..<actualFDs where fds[j].proc_fdtype == UInt32(PROX_FDTYPE_SOCKET) {
                var si = socket_fdinfo()
                let got = proc_pidfdinfo(pid, fds[j].proc_fd, PROC_PIDFDSOCKETINFO, &si, sockInfoSize)
                guard got == sockInfoSize, si.psi.soi_kind == SOCKINFO_TCP else { continue }
                guard si.psi.soi_proto.pri_tcp.tcpsi_state == TSI_S_ESTABLISHED else { continue }
                let ini = si.psi.soi_proto.pri_tcp.tcpsi_ini
                let lport = UInt16(bigEndian: UInt16(truncatingIfNeeded: ini.insi_lport))
                let fport = UInt16(bigEndian: UInt16(truncatingIfNeeded: ini.insi_fport))
                guard lport == clientPort && fport == serverPort else { continue }
                if isLoopbackInSockInfo(ini) {
                    return pid
                }
            }
        }
        return nil
    }

    private static func isLoopbackInSockInfo(_ ini: in_sockinfo) -> Bool {
        if (ini.insi_vflag & UInt8(INI_IPV4)) != 0 {
            let laddr = UInt32(bigEndian: ini.insi_laddr.ina_46.i46a_addr4.s_addr)
            let faddr = UInt32(bigEndian: ini.insi_faddr.ina_46.i46a_addr4.s_addr)
            return laddr == INADDR_LOOPBACK && faddr == INADDR_LOOPBACK
        }
        if (ini.insi_vflag & UInt8(INI_IPV6)) != 0 {
            let l6 = ini.insi_laddr.ina_6
            let f6 = ini.insi_faddr.ina_6
            return isLoopbackIn6Addr(l6) && isLoopbackIn6Addr(f6)
        }
        return false
    }

    private static func isLoopbackIn6Addr(_ addr: in6_addr) -> Bool {
        var copy = addr
        return withUnsafeBytes(of: &copy) { raw in
            isLoopbackV6(raw: raw, offset: 0)
        }
    }

    private static func processPath(pid: pid_t) -> String? {
        var buf = [CChar](repeating: 0, count: Int(MAXPATHLEN) * 4)
        let len = proc_pidpath(pid, &buf, UInt32(buf.count))
        guard len > 0 else { return nil }
        return String(cString: buf)
    }

    private static func processUID(pid: pid_t) -> uid_t? {
        var mib: [Int32] = [CTL_KERN, KERN_PROC, KERN_PROC_PID, pid]
        var kp = kinfo_proc()
        var size = MemoryLayout<kinfo_proc>.size
        guard sysctl(&mib, UInt32(mib.count), &kp, &size, nil, 0) == 0,
              size == MemoryLayout<kinfo_proc>.size else {
            return nil
        }
        return kp.kp_eproc.e_ucred.cr_uid
    }

    private static func isTailscaleExecutableName(_ path: String) -> Bool {
        let name = URL(fileURLWithPath: path).lastPathComponent
        return name == "tailscaled" || name == "IPNExtension" || name.hasPrefix("io.tailscale.ipn")
    }

    static func isTrustedTailscalePID(_ pid: pid_t) -> Bool {
        guard pid > 0, let path = processPath(pid: pid) else { return false }
        if isSignedTailscaleProcess(pid: pid, path: path) {
            return true
        }
        let name = URL(fileURLWithPath: path).lastPathComponent
        if name == "tailscaled", processUID(pid: pid) == 0 {
            return true
        }
        return false
    }

    private static func isSignedTailscaleProcess(pid: pid_t, path: String? = nil) -> Bool {
        guard let resolvedPath = path ?? processPath(pid: pid), isTailscaleExecutableName(resolvedPath) else {
            return false
        }
        var code: SecCode?
        let attrs = [kSecGuestAttributePid: pid] as CFDictionary
        guard SecCodeCopyGuestWithAttributes(nil, attrs, [], &code) == errSecSuccess, let code else {
            return false
        }
        guard let req = compiledTailscaleRequirement else {
            return false
        }
        return SecCodeCheckValidity(code, [], req) == errSecSuccess
    }

    private static func hasRunningRootTailscaleDaemon() -> Bool {
        var mib: [Int32] = [CTL_KERN, KERN_PROC, KERN_PROC_ALL]
        var size = 0
        guard sysctl(&mib, UInt32(mib.count), nil, &size, nil, 0) == 0, size > 0 else {
            return false
        }
        let count = (size / MemoryLayout<kinfo_proc>.stride) + 32
        var procs = [kinfo_proc](repeating: kinfo_proc(), count: count)
        var actualSize = count * MemoryLayout<kinfo_proc>.stride
        guard sysctl(&mib, UInt32(mib.count), &procs, &actualSize, nil, 0) == 0 else {
            return false
        }
        let procCount = actualSize / MemoryLayout<kinfo_proc>.stride
        for i in 0..<procCount {
            let proc = procs[i]
            guard proc.kp_eproc.e_ucred.cr_uid == 0 else { continue }
            let pid = proc.kp_proc.p_pid
            if isTrustedTailscalePID(pid) {
                return true
            }
        }
        return false
    }
}
