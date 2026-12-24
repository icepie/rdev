import Foundation
import MachO

struct UpdateManifest: Sendable {
    struct PlatformAsset: Sendable {
        let version: String?
        let urls: [String]?
        let url: String?
        let sha256: String
        let xzUrls: [String]?
        let xzUrl: String?
        let xzSha256: String?
        let xzArm64Urls: [String]?
        let xzArm64Url: String?
        let xzArm64Sha256: String?

        init?(dictionary dict: [String: Any]) {
            guard let sha256 = dict["sha256"] as? String else { return nil }
            let rawVersion = (dict["version"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
            self.version = rawVersion?.isEmpty == false ? rawVersion : nil
            self.urls = dict["urls"] as? [String]
            self.url = dict["url"] as? String
            self.sha256 = sha256
            self.xzUrls = dict["xzUrls"] as? [String]
            self.xzUrl = (dict["xzUrl"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
            let rawXzSha = (dict["xzSha256"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
            self.xzSha256 = rawXzSha?.isEmpty == false ? rawXzSha : nil
            self.xzArm64Urls = dict["xzArm64Urls"] as? [String]
            self.xzArm64Url = (dict["xzArm64Url"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
            let rawXzArm64Sha = (dict["xzArm64Sha256"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
            self.xzArm64Sha256 = rawXzArm64Sha?.isEmpty == false ? rawXzArm64Sha : nil
        }

        var resolvedURLs: [URL] {
            let raw = (urls?.isEmpty == false ? urls! : (url.map { [$0] } ?? []))
            return raw.compactMap { URL(string: $0) }
        }

        var resolvedXzURLs: [URL] {
            let raw = (xzUrls?.isEmpty == false ? xzUrls! : (xzUrl.flatMap { $0.isEmpty ? nil : [$0] } ?? []))
            return raw.compactMap { URL(string: $0) }
        }

        var resolvedXzArm64URLs: [URL] {
            let raw = (xzArm64Urls?.isEmpty == false ? xzArm64Urls! : (xzArm64Url.flatMap { $0.isEmpty ? nil : [$0] } ?? []))
            return raw.compactMap { URL(string: $0) }
        }

        func preferredDownload(supportsArm64Xz: Bool) -> (urls: [URL], sha256: String)? {
            if supportsArm64Xz, !resolvedXzArm64URLs.isEmpty, let sha = xzArm64Sha256 {
                return (resolvedXzArm64URLs, sha.lowercased())
            }
            if !resolvedXzURLs.isEmpty, let sha = xzSha256 {
                return (resolvedXzURLs, sha.lowercased())
            }
            guard !resolvedURLs.isEmpty else { return nil }
            return (resolvedURLs, sha256.lowercased())
        }
    }

    let version: String?
    let notes: String?
    let notesI18n: [String: String]?
    let platforms: [String: PlatformAsset]

    init(data: Data) throws {
        let dict = try JSONObject.decode(data)
        let rawVersion = (dict["version"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
        let topVersion = rawVersion?.isEmpty == false ? rawVersion : nil
        guard let rawPlatforms = dict["platforms"] as? [String: Any] else {
            throw NSError(domain: "TailRemoteUpdater", code: 1, userInfo: [
                NSLocalizedDescriptionKey: "Invalid update manifest."
            ])
        }
        var parsedPlatforms: [String: PlatformAsset] = [:]
        for (k, v) in rawPlatforms {
            if let obj = v as? [String: Any], let asset = PlatformAsset(dictionary: obj) { parsedPlatforms[k] = asset }
        }
        guard topVersion != nil || parsedPlatforms.values.contains(where: { $0.version != nil }) else {
            throw NSError(domain: "TailRemoteUpdater", code: 1, userInfo: [
                NSLocalizedDescriptionKey: "Invalid update manifest."
            ])
        }
        self.version = topVersion
        self.notes = dict["notes"] as? String
        self.notesI18n = dict["notesI18n"] as? [String: String]
        self.platforms = parsedPlatforms
    }

    func localizedNotes(for langCode: String) -> String {
        if let localized = notesI18n?[langCode], !localized.isEmpty {
            return localized
        }
        return notes ?? ""
    }

    func assetForCurrentMac() -> PlatformAsset? {
        #if arch(arm64)
        return platforms["macos-arm64"] ?? platforms["macos"]
        #else
        return platforms["macos-x86_64"] ?? platforms["macos"]
        #endif
    }
}

struct UpdateRelease: Equatable, Sendable {
    let version: String
    let notes: String
    let urls: [URL]
    let sha256: String
}

enum SemVer {
    static func parseStrict(_ raw: String) -> [Int]? {
        var cleaned = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if cleaned.hasPrefix("v") || cleaned.hasPrefix("V") {
            cleaned.removeFirst()
        }
        if let suffixStart = cleaned.firstIndex(where: { $0 == "-" || $0 == "+" }) {
            cleaned = String(cleaned[..<suffixStart])
        }
        guard !cleaned.isEmpty else { return nil }
        let parts = cleaned.split(separator: ".", omittingEmptySubsequences: false)
        guard !parts.isEmpty else { return nil }
        var numbers: [Int] = []
        numbers.reserveCapacity(parts.count)
        for part in parts {
            guard !part.isEmpty,
                  part.allSatisfy({ $0 >= "0" && $0 <= "9" }),
                  let value = Int(part), value >= 0 else {
                return nil
            }
            numbers.append(value)
        }
        return numbers
    }

    static func isNewer(_ remote: String, than local: String) -> Bool {
        guard let r = parseStrict(remote), let l = parseStrict(local) else { return false }
        let count = max(r.count, l.count)
        for i in 0..<count {
            let rv = i < r.count ? r[i] : 0
            let lv = i < l.count ? l[i] : 0
            if rv != lv { return rv > lv }
        }
        return false
    }
}

struct InstalledAppBundle: Equatable, Sendable {
    static let expectedBundleIdentifier = "com.reddawn.tailremote"
    static let expectedPackageType = "APPL"

    let bundleURL: URL
    let executableURL: URL
    let executableName: String
    let version: String

    static func currentProcessExecutableURL() -> URL? {
        var size: UInt32 = 0
        _ = _NSGetExecutablePath(nil, &size)
        guard size > 0 else { return nil }
        var buffer = [CChar](repeating: 0, count: Int(size))
        guard _NSGetExecutablePath(&buffer, &size) == 0 else { return nil }
        let path = String(cString: buffer)
        guard !path.isEmpty else { return nil }
        return URL(fileURLWithPath: path)
    }

    private static func realPath(_ path: String) -> String? {
        guard let resolved = Darwin.realpath(path, nil) else { return nil }
        defer { free(resolved) }
        return String(cString: resolved)
    }

    private static func lstatMode(_ path: String) -> mode_t? {
        var st = stat()
        guard Darwin.lstat(path, &st) == 0 else { return nil }
        return st.st_mode & S_IFMT
    }

    static func resolve(executableURL: URL?) -> InstalledAppBundle? {
        guard let executableURL,
              let realExec = realPath(executableURL.path),
              lstatMode(realExec) == S_IFREG else {
            return nil
        }
        let realExecURL = URL(fileURLWithPath: realExec)
        let macosDir = realExecURL.deletingLastPathComponent()
        let contentsDir = macosDir.deletingLastPathComponent()
        let appURL = contentsDir.deletingLastPathComponent()
        guard macosDir.lastPathComponent == "MacOS",
              contentsDir.lastPathComponent == "Contents" else {
            return nil
        }
        return validate(appBundleURL: appURL, expectedExecutableName: realExecURL.lastPathComponent)
    }

    static func validate(appBundleURL: URL, expectedExecutableName: String? = nil) -> InstalledAppBundle? {
        let appPath = appBundleURL.path
        guard appPath.hasPrefix("/"),
              appPath != "/",
              appBundleURL.pathExtension == "app",
              appBundleURL.lastPathComponent != ".app" else {
            return nil
        }
        let contentsURL = appBundleURL.appendingPathComponent("Contents", isDirectory: true)
        let macosURL = contentsURL.appendingPathComponent("MacOS", isDirectory: true)
        let plistURL = contentsURL.appendingPathComponent("Info.plist", isDirectory: false)
        guard lstatMode(appPath) == S_IFDIR,
              lstatMode(contentsURL.path) == S_IFDIR,
              lstatMode(macosURL.path) == S_IFDIR,
              lstatMode(plistURL.path) == S_IFREG else {
            return nil
        }
        guard let data = try? Data(contentsOf: plistURL),
              let plist = try? PropertyListSerialization.propertyList(from: data, options: [], format: nil) as? [String: Any] else {
            return nil
        }
        guard (plist["CFBundleIdentifier"] as? String) == expectedBundleIdentifier,
              (plist["CFBundlePackageType"] as? String) == expectedPackageType,
              let bundleExec = plist["CFBundleExecutable"] as? String,
              !bundleExec.isEmpty,
              !bundleExec.contains("/"),
              bundleExec != ".",
              bundleExec != ".." else {
            return nil
        }
        if let expectedExecutableName, bundleExec != expectedExecutableName {
            return nil
        }
        let execURL = macosURL.appendingPathComponent(bundleExec, isDirectory: false)
        guard lstatMode(execURL.path) == S_IFREG else { return nil }
        guard let rawVersion = (plist["CFBundleShortVersionString"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
              SemVer.parseStrict(rawVersion) != nil else {
            return nil
        }
        return InstalledAppBundle(
            bundleURL: appBundleURL,
            executableURL: execURL,
            executableName: bundleExec,
            version: rawVersion
        )
    }
}
