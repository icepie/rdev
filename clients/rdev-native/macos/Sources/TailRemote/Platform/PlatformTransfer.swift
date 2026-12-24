import AppKit
import Foundation
import os
import UniformTypeIdentifiers

/// Manages bidirectional clipboard sync and tokenized file transfers on macOS.
@MainActor
final class PlatformTransfer {
    struct DownloadEntry {
        let url: URL
        let name: String
        let size: Int64
    }

    nonisolated static let maxClipboardTextBytes = 2 * 1024 * 1024
    nonisolated static let maxRelativePathDepth = 32
    nonisolated static let maxRelativePathBytes = 1024
    nonisolated static let maxSegmentBytes = 255
    nonisolated static let maxTransferIdLength = 48
    private nonisolated static let clipboardFileTTL: TimeInterval = 24 * 60 * 60
    private nonisolated static let concealedPasteboardType = NSPasteboard.PasteboardType("org.nspasteboard.ConcealedType")
    private nonisolated static let transientPasteboardType = NSPasteboard.PasteboardType("org.nspasteboard.TransientType")
    private var timer: Timer?
    var pasteboard: NSPasteboard = .general {
        didSet { lastChangeCount = pasteboard.changeCount }
    }
    private var lastChangeCount = NSPasteboard.general.changeCount
    private var downloads: [String: DownloadEntry] = [:]
    private var downloadOrder: [String] = []
    private struct DirReservationEntry {
        let resolved: String
        var lastUsed: TimeInterval
    }
    private struct ProbedFolderEntry {
        var expiresAt: TimeInterval
        var activeCount: Int = 0
    }
    private struct CacheState {
        var dirReservations: [String: DirReservationEntry] = [:]
        var probedFolders: [String: ProbedFolderEntry] = [:]
    }
    private let cacheLock = OSAllocatedUnfairLock(initialState: CacheState())
    private nonisolated static let maxDirReservations = 4096
    private nonisolated static let dirReservationTTL: TimeInterval = 60 * 60
    private nonisolated static let maxProbedFolders = 64
    private nonisolated static let probedFolderTTL: TimeInterval = 15 * 60
    var onClipboardEvent: ((Data) -> Void)?

    func setWatching(_ active: Bool) {
        if active {
            guard timer == nil else { return }
            HTTPFileIO.async {
                Self.pruneOldClipboardFiles()
            }
            lastChangeCount = pasteboard.changeCount
            timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
                Task { @MainActor in self?.pollPasteboard() }
            }
        } else {
            timer?.invalidate()
            timer = nil
        }
    }

    private func isConcealedPasteboard(_ pb: NSPasteboard) -> Bool {
        let types = pb.types ?? []
        return types.contains(Self.concealedPasteboardType) || types.contains(Self.transientPasteboardType)
    }

    func clipboardText() -> String {
        guard !isConcealedPasteboard(pasteboard),
              let text = pasteboard.string(forType: .string),
              text.utf8.count <= Self.maxClipboardTextBytes else { return "" }
        return text
    }

    func setClipboardText(_ text: String) throws {
        try setClipboardContent(text: text, html: nil)
    }

    func setClipboardContent(text: String?, html: String?) throws {
        let textBytes = text?.utf8.count ?? 0
        let htmlBytes = html?.utf8.count ?? 0
        guard textBytes <= Self.maxClipboardTextBytes,
              htmlBytes <= Self.maxClipboardTextBytes,
              textBytes + htmlBytes <= Self.maxClipboardTextBytes else {
            throw PlatformError("Clipboard content exceeds 2 MB limit.", status: 413)
        }
        let pb = pasteboard
        pb.clearContents()
        if let html, !html.isEmpty {
            pb.setString(html, forType: .html)
        }
        if let text, !text.isEmpty {
            pb.setString(text, forType: .string)
        } else if (html == nil || html?.isEmpty == true), let text {
            pb.setString(text, forType: .string)
        }
        lastChangeCount = pb.changeCount
    }

    nonisolated static func isValidTransferId(_ id: String) -> Bool {
        guard !id.isEmpty, id.utf8.count <= maxTransferIdLength else { return false }
        return id.utf8.allSatisfy { b in
            (0x41...0x5A).contains(b) ||
            (0x61...0x7A).contains(b) ||
            (0x30...0x39).contains(b) ||
            b == 0x5F || b == 0x2D
        }
    }

    nonisolated static func parseSafeRelativePath(_ raw: String, percentDecode: Bool = true) -> [String]? {
        let path: String
        if percentDecode {
            guard let decoded = raw.removingPercentEncoding else { return nil }
            path = decoded
        } else {
            path = raw
        }
        guard !path.isEmpty, path.utf8.count <= maxRelativePathBytes else { return nil }
        if path.hasPrefix("/") || path.hasSuffix("/") || path.contains("\\") { return nil }
        for b in path.utf8 {
            if b < 0x20 || b == 0x7F { return nil }
        }
        let rawSegments = path.split(separator: "/", omittingEmptySubsequences: false)
        guard !rawSegments.isEmpty, rawSegments.count <= maxRelativePathDepth else { return nil }
        var segments: [String] = []
        segments.reserveCapacity(rawSegments.count)
        for sub in rawSegments {
            let seg = stripBidiControlChars(String(sub))
            if seg.isEmpty || seg == "." || seg == ".." || seg.utf8.count > maxSegmentBytes || seg.contains(":") {
                return nil
            }
            segments.append(seg)
        }
        return segments
    }

    private nonisolated static func lstatMode(at path: String) -> mode_t? {
        var st = stat()
        guard Darwin.lstat(path, &st) == 0 else { return nil }
        return st.st_mode & S_IFMT
    }

    private nonisolated static func hasParentTraversalComponent(_ path: String) -> Bool {
        path.split(separator: "/").contains("..")
    }

    /// Registers a canonical directory path returned by a recent drop-target probe.
    @discardableResult
    nonisolated func registerProbedFolder(_ rawPath: String) -> String? {
        guard !rawPath.isEmpty, rawPath.hasPrefix("/"), !Self.hasParentTraversalComponent(rawPath) else {
            return nil
        }
        guard Self.lstatMode(at: rawPath) == S_IFDIR else { return nil }
        let canonical = URL(fileURLWithPath: rawPath).resolvingSymlinksInPath().standardizedFileURL.path
        guard Self.lstatMode(at: canonical) == S_IFDIR,
              FileManager.default.isWritableFile(atPath: canonical) else {
            return nil
        }
        let now = CFAbsoluteTimeGetCurrent()
        let expiry = now + Self.probedFolderTTL
        cacheLock.withLock { state in
            if state.probedFolders.count >= Self.maxProbedFolders {
                for (k, v) in state.probedFolders where v.activeCount == 0 && v.expiresAt <= now {
                    state.probedFolders.removeValue(forKey: k)
                }
            }
            while state.probedFolders.count >= Self.maxProbedFolders {
                var oldestKey: String?
                var oldestTime = Double.infinity
                for (k, v) in state.probedFolders where v.activeCount == 0 && v.expiresAt < oldestTime {
                    oldestKey = k
                    oldestTime = v.expiresAt
                }
                guard let key = oldestKey else { break }
                state.probedFolders.removeValue(forKey: key)
            }
            var entry = state.probedFolders[canonical] ?? ProbedFolderEntry(expiresAt: expiry, activeCount: 0)
            entry.expiresAt = expiry
            state.probedFolders[canonical] = entry
        }
        return canonical
    }

    /// Strictly validates a destination folder path for `destination == "folder"`.
    /// Only accepts canonicalized real directories currently present in the live probed-folder TTL allowlist.
    nonisolated func validateFolderDestination(
        _ rawPath: String,
        percentDecode: Bool = true
    ) throws -> URL {
        try validateAndOptionallyLeaseFolderDestination(rawPath, percentDecode: percentDecode, acquireLease: false).url
    }

    private nonisolated func validateAndOptionallyLeaseFolderDestination(
        _ rawPath: String,
        percentDecode: Bool,
        acquireLease: Bool
    ) throws -> (url: URL, releaseLease: (@Sendable () -> Void)?) {
        let decoded: String
        if percentDecode {
            guard let d = rawPath.removingPercentEncoding else {
                throw PlatformError("Invalid destination folder.", status: 400)
            }
            decoded = d
        } else {
            decoded = rawPath
        }
        guard !decoded.isEmpty,
              decoded.utf8.count <= 2048,
              decoded.hasPrefix("/"),
              !decoded.contains("\\"),
              !Self.hasParentTraversalComponent(decoded),
              decoded.utf8.allSatisfy({ $0 >= 0x20 && $0 != 0x7F }) else {
            throw PlatformError("Invalid destination folder.", status: 400)
        }
        let trimmed = decoded.hasSuffix("/") && decoded.count > 1 ? String(decoded.dropLast()) : decoded
        // Reject symlinks directly at the requested path.
        guard Self.lstatMode(at: trimmed) == S_IFDIR else {
            throw PlatformError("Invalid destination folder.", status: 400)
        }
        let canonicalURL = URL(fileURLWithPath: trimmed).resolvingSymlinksInPath().standardizedFileURL
        let canonical = canonicalURL.path
        guard Self.lstatMode(at: canonical) == S_IFDIR,
              FileManager.default.isWritableFile(atPath: canonical) else {
            throw PlatformError("Destination folder is not writable.", status: 403)
        }

        let now = CFAbsoluteTimeGetCurrent()
        let isProbed = cacheLock.withLock { state -> Bool in
            guard var entry = state.probedFolders[canonical],
                  entry.activeCount > 0 || entry.expiresAt > now else {
                return false
            }
            entry.expiresAt = now + Self.probedFolderTTL
            if acquireLease {
                entry.activeCount += 1
            }
            state.probedFolders[canonical] = entry
            return true
        }
        guard isProbed else {
            throw PlatformError("Destination folder is not permitted.", status: 403)
        }
        guard acquireLease else {
            return (canonicalURL, nil)
        }
        let lock = cacheLock
        let released = OSAllocatedUnfairLock(initialState: false)
        let release: @Sendable () -> Void = {
            let shouldRelease = released.withLock { done -> Bool in
                if done { return false }
                done = true
                return true
            }
            guard shouldRelease else { return }
            let finishTime = CFAbsoluteTimeGetCurrent()
            lock.withLock { state in
                guard var entry = state.probedFolders[canonical] else { return }
                entry.activeCount = max(0, entry.activeCount - 1)
                entry.expiresAt = finishTime + Self.probedFolderTTL
                state.probedFolders[canonical] = entry
            }
        }
        return (canonicalURL, release)
    }

    private nonisolated static func ensureSafeSubdirectories(under root: URL, segments: [String]) throws -> URL {
        var cur = root
        for seg in segments {
            cur = cur.appendingPathComponent(seg, isDirectory: true)
            if let mode = lstatMode(at: cur.path) {
                guard mode == S_IFDIR else {
                    throw PlatformError("Invalid destination directory.", status: 400)
                }
            } else {
                do {
                    try FileManager.default.createDirectory(at: cur, withIntermediateDirectories: false)
                } catch {
                    guard lstatMode(at: cur.path) == S_IFDIR else {
                        throw PlatformError("Could not create destination subdirectory.", status: 500)
                    }
                }
            }
        }
        return cur
    }

    struct ResolvedClipboardFile: Sendable {
        let url: URL
        let isRegularFile: Bool
    }

    func resolveClipboardFiles(_ filenames: [String]) throws -> [ResolvedClipboardFile] {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("TailRemoteClipboard", isDirectory: true)
        guard Self.lstatMode(at: dir.path) == S_IFDIR else {
            throw PlatformError("No valid clipboard files.", status: 400)
        }
        var items: [ResolvedClipboardFile] = []
        for raw in filenames {
            guard let segments = Self.parseSafeRelativePath(raw, percentDecode: false) else { continue }
            var cur = dir
            var valid = true
            var leafIsRegularFile = false
            for (idx, seg) in segments.enumerated() {
                cur = cur.appendingPathComponent(seg)
                guard let mode = Self.lstatMode(at: cur.path), mode != S_IFLNK else {
                    valid = false
                    break
                }
                if idx + 1 < segments.count {
                    if mode != S_IFDIR {
                        valid = false
                        break
                    }
                } else {
                    if mode == S_IFREG {
                        leafIsRegularFile = true
                    } else if mode != S_IFDIR {
                        valid = false
                        break
                    }
                }
            }
            if valid {
                items.append(ResolvedClipboardFile(url: cur, isRegularFile: leafIsRegularFile))
            }
        }
        guard !items.isEmpty else {
            throw PlatformError("No valid clipboard files.", status: 400)
        }
        return items
    }

    func writeClipboardFiles(_ items: [ResolvedClipboardFile]) {
        guard !items.isEmpty else { return }
        let pb = pasteboard
        pb.clearContents()
        // For a single PNG/JPEG screenshot, also place image representation so chat/design apps paste inline.
        if items.count == 1, items[0].isRegularFile,
           ["png", "jpg", "jpeg", "webp", "gif"].contains(items[0].url.pathExtension.lowercased()),
           let image = NSImage(contentsOf: items[0].url) {
            pb.writeObjects([image, items[0].url as NSURL])
        } else {
            pb.writeObjects(items.map { $0.url as NSURL })
        }
        lastChangeCount = pb.changeCount
    }

    func setClipboardFiles(_ filenames: [String]) throws {
        let items = try resolveClipboardFiles(filenames)
        writeClipboardFiles(items)
    }

    private nonisolated func resolveOrReserveTopDir(
        in baseDir: URL,
        destination: String,
        transferId: String,
        requestedTopDir: String
    ) throws -> String {
        let key = "\(destination)\u{1F}\(transferId)\u{1F}\(requestedTopDir)"
        let now = CFAbsoluteTimeGetCurrent()
        return try cacheLock.withLock { state in
            if var existing = state.dirReservations[key] {
                if now - existing.lastUsed <= Self.dirReservationTTL {
                    existing.lastUsed = now
                    state.dirReservations[key] = existing
                    return existing.resolved
                }
                state.dirReservations.removeValue(forKey: key)
            }
            func pruneAndStore(_ resolved: String) -> String {
                if state.dirReservations.count >= Self.maxDirReservations {
                    let cutoff = now - Self.dirReservationTTL
                    for (k, v) in state.dirReservations where v.lastUsed < cutoff {
                        state.dirReservations.removeValue(forKey: k)
                    }
                }
                while state.dirReservations.count >= Self.maxDirReservations {
                    var oldestKey: String?
                    var oldestTime = Double.infinity
                    for (k, v) in state.dirReservations where v.lastUsed < oldestTime {
                        oldestKey = k
                        oldestTime = v.lastUsed
                    }
                    guard let oldest = oldestKey else { break }
                    state.dirReservations.removeValue(forKey: oldest)
                }
                state.dirReservations[key] = DirReservationEntry(resolved: resolved, lastUsed: now)
                return resolved
            }
            func tryReserve(_ name: String) throws -> Bool {
                let candidate = baseDir.appendingPathComponent(name, isDirectory: true)
                if Darwin.mkdir(candidate.path, 0o755) == 0 {
                    return true
                }
                if errno == EEXIST {
                    return false
                }
                throw PlatformError("Could not reserve destination directory.", status: 500)
            }
            if try tryReserve(requestedTopDir) {
                return pruneAndStore(requestedTopDir)
            }
            for i in 1...999 {
                let candidate = "\(requestedTopDir) (\(i))"
                if try tryReserve(candidate) {
                    return pruneAndStore(candidate)
                }
            }
            throw PlatformError("Could not reserve destination directory.", status: 500)
        }
    }

    nonisolated func createUploadFile(
        filename rawName: String,
        destination: String,
        relativePath rawRelativePath: String? = nil,
        transferId: String? = nil,
        isDirectory: Bool = false,
        destinationPath: String? = nil,
        baseDirectoryOverride: URL? = nil
    ) throws -> (url: URL, handle: FileHandle?, relativePath: String) {
        let res = try createUploadFileWithLease(
            filename: rawName,
            destination: destination,
            relativePath: rawRelativePath,
            transferId: transferId,
            isDirectory: isDirectory,
            destinationPath: destinationPath,
            baseDirectoryOverride: baseDirectoryOverride,
            acquireFolderLease: false
        )
        return (res.url, res.handle, res.relativePath)
    }

    nonisolated func createUploadFileWithLease(
        filename rawName: String,
        destination: String,
        relativePath rawRelativePath: String? = nil,
        transferId: String? = nil,
        isDirectory: Bool = false,
        destinationPath: String? = nil,
        baseDirectoryOverride: URL? = nil,
        acquireFolderLease: Bool = true
    ) throws -> (url: URL, handle: FileHandle?, relativePath: String, releaseLease: (@Sendable () -> Void)?) {
        if let transferId, !transferId.isEmpty, !Self.isValidTransferId(transferId) {
            throw PlatformError("Invalid transfer ID.", status: 400)
        }

        var dirSegments: [String]
        let leafName: String
        if let rawRelativePath, !rawRelativePath.isEmpty {
            guard var parsed = Self.parseSafeRelativePath(rawRelativePath, percentDecode: true) else {
                throw PlatformError("Invalid relative path.", status: 400)
            }
            if isDirectory {
                dirSegments = parsed
                leafName = parsed.last ?? ""
            } else {
                leafName = parsed.removeLast()
                dirSegments = parsed
            }
        } else {
            let sanitized = Self.sanitizeFilename(rawName)
            if isDirectory {
                dirSegments = [sanitized]
                leafName = sanitized
            } else {
                dirSegments = []
                leafName = sanitized
            }
        }

        let baseDir: URL
        var releaseLease: (@Sendable () -> Void)?
        if let baseDirectoryOverride {
            baseDir = baseDirectoryOverride
        } else {
            switch destination {
            case "folder":
                guard let destinationPath, !destinationPath.isEmpty else {
                    throw PlatformError("Missing destination folder.", status: 400)
                }
                let validated = try validateAndOptionallyLeaseFolderDestination(
                    destinationPath,
                    percentDecode: true,
                    acquireLease: acquireFolderLease && !isDirectory
                )
                baseDir = validated.url
                releaseLease = validated.releaseLease
            case "desktop":
                baseDir = FileManager.default.urls(for: .desktopDirectory, in: .userDomainMask)[0]
            case "clipboard":
                baseDir = FileManager.default.temporaryDirectory.appendingPathComponent("TailRemoteClipboard", isDirectory: true)
                try FileManager.default.createDirectory(at: baseDir, withIntermediateDirectories: true)
                guard Self.lstatMode(at: baseDir.path) == S_IFDIR else {
                    throw PlatformError("Invalid clipboard directory.", status: 500)
                }
                Self.pruneOldClipboardFiles()
            default:
                baseDir = FileManager.default.urls(for: .downloadsDirectory, in: .userDomainMask)[0]
            }
        }

        do {
            if destination == "clipboard" {
                if let transferId, !transferId.isEmpty {
                    dirSegments.insert(transferId, at: 0)
                }
            } else if let transferId, !transferId.isEmpty, !dirSegments.isEmpty {
                dirSegments[0] = try resolveOrReserveTopDir(
                    in: baseDir,
                    destination: destination,
                    transferId: transferId,
                    requestedTopDir: dirSegments[0]
                )
            }

            let targetDir = try Self.ensureSafeSubdirectories(under: baseDir, segments: dirSegments)
            if isDirectory {
                releaseLease?()
                return (targetDir, nil, dirSegments.joined(separator: "/"), nil)
            }
            let (url, handle) = try Self.createExclusiveFile(in: targetDir, filename: leafName)
            let storedPath = (dirSegments + [url.lastPathComponent]).joined(separator: "/")
            return (url, handle, storedPath, releaseLease)
        } catch {
            releaseLease?()
            throw error
        }
    }

    func download(for token: String) -> DownloadEntry? {
        downloads[token]
    }

    static func htmlContainsMedia(_ html: String) -> Bool {
        html.range(
            of: #"<(?:img|svg|picture|canvas|video|object)\b|data:image/"#,
            options: [.regularExpression, .caseInsensitive]
        ) != nil
    }

    func pollPasteboard() {
        let pb = pasteboard
        let current = pb.changeCount
        guard current != lastChangeCount else { return }
        lastChangeCount = current

        // Check for copied file URLs first (Finder ⌘C).
        if isConcealedPasteboard(pb) {
            return
        }
        if let urls = pb.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true]) as? [URL],
           !urls.isEmpty {
            let maxClipboardExportFiles = 16
            let maxScanUrls = 64
            let maxDownloadEntries = 64
            var exported: [(token: String, entry: DownloadEntry)] = []
            for url in urls.prefix(maxScanUrls) {
                if exported.count >= maxClipboardExportFiles { break }
                var isDir: ObjCBool = false
                if FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir), !isDir.boolValue,
                   let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
                   let size = attrs[.size] as? Int64, size > 0 {
                    let token = UUID().uuidString
                    let entry = DownloadEntry(url: url, name: url.lastPathComponent, size: size)
                    exported.append((token: token, entry: entry))
                }
            }
            if !exported.isEmpty {
                for item in exported {
                    while downloadOrder.count >= maxDownloadEntries {
                        let oldest = downloadOrder.removeFirst()
                        downloads.removeValue(forKey: oldest)
                    }
                    downloads[item.token] = item.entry
                    downloadOrder.append(item.token)
                }
                let records = exported.map { item in
                    BinaryControlFrame.ClipboardFileRecord(
                        size: UInt64(max(0, item.entry.size)),
                        token: item.token,
                        name: item.entry.name
                    )
                }
                if let frame = BinaryControlFrame.encodeClipboardFiles(records) {
                    onClipboardEvent?(frame)
                }
                return
            }
        }

        let types = pb.types ?? []
        let hasImageOrAttachment = types.contains { type in
            type == .png || type == .tiff || type == .pdf || type == .rtfd ||
            UTType(type.rawValue)?.conforms(to: .image) == true
        }
        let htmlHasMedia = !hasImageOrAttachment && (pb.string(forType: .html).map(Self.htmlContainsMedia) == true)
        let text = pb.string(forType: .string)
        let hasNonEmptyText = text.map { !$0.isEmpty } ?? false
        if hasImageOrAttachment || htmlHasMedia || (!types.isEmpty && !hasNonEmptyText) {
            onClipboardEvent?(BinaryControlFrame.encodeClipboardRich())
            return
        }

        if let text, !text.isEmpty, text.utf8.count <= Self.maxClipboardTextBytes {
            if text.utf8.count <= 64 * 1024 {
                onClipboardEvent?(BinaryControlFrame.encodeClipboardText(text))
            } else {
                onClipboardEvent?(BinaryControlFrame.encodeClipboardTextFetch())
            }
        }
    }

    private nonisolated static func pruneOldClipboardFiles() {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("TailRemoteClipboard", isDirectory: true)
        guard let items = try? FileManager.default.contentsOfDirectory(
            at: dir, includingPropertiesForKeys: [.contentModificationDateKey], options: .skipsHiddenFiles
        ) else { return }
        let cutoff = Date().addingTimeInterval(-clipboardFileTTL)
        for url in items {
            let mtime = (try? url.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast
            if mtime < cutoff {
                try? FileManager.default.removeItem(at: url)
            }
        }
    }

    private nonisolated static func isBidiControlScalar(_ scalar: Unicode.Scalar) -> Bool {
        switch scalar.value {
        case 0x061C, 0x200E, 0x200F, 0x202A...0x202E, 0x2066...0x2069:
            return true
        default:
            return false
        }
    }

    nonisolated static func stripBidiControlChars(_ s: String) -> String {
        String(s.unicodeScalars.filter { !isBidiControlScalar($0) })
    }

    nonisolated static func sanitizeFilename(_ raw: String) -> String {
        let decoded = raw.removingPercentEncoding ?? raw
        let base = stripBidiControlChars(URL(fileURLWithPath: decoded).lastPathComponent)
            .replacingOccurrences(of: "/", with: "_")
            .replacingOccurrences(of: ":", with: "_")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        if base.isEmpty || base == "." || base == ".." {
            return "file-\(Int(Date().timeIntervalSince1970))"
        }
        return base
    }

    private nonisolated static func createExclusiveFile(in directory: URL, filename: String) throws -> (url: URL, handle: FileHandle) {
        func tryOpen(_ candidate: URL) throws -> FileHandle? {
            let fd = Darwin.open(candidate.path, O_WRONLY | O_CREAT | O_EXCL, 0o644)
            if fd >= 0 {
                return FileHandle(fileDescriptor: fd, closeOnDealloc: true)
            }
            if errno == EEXIST { return nil }
            throw NSError(domain: NSPOSIXErrorDomain, code: Int(errno))
        }

        let initial = directory.appendingPathComponent(filename)
        if let handle = try tryOpen(initial) { return (initial, handle) }

        let ext = initial.pathExtension
        let stem = ext.isEmpty ? filename : String(filename.dropLast(ext.count + 1))
        for i in 1...999 {
            let nextName = ext.isEmpty ? "\(stem) (\(i))" : "\(stem) (\(i)).\(ext)"
            let next = directory.appendingPathComponent(nextName)
            if let handle = try tryOpen(next) { return (next, handle) }
        }
        let fallback = directory.appendingPathComponent("\(UUID().uuidString)-\(filename)")
        guard let handle = try tryOpen(fallback) else {
            throw NSError(domain: NSPOSIXErrorDomain, code: Int(EEXIST))
        }
        return (fallback, handle)
    }
}
