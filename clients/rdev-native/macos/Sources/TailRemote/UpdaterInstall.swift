import CommonCrypto
import Foundation

extension AppUpdater {

    // MARK: - Networking & Verification

    func fetchManifest(
        completion: @escaping @MainActor (Result<UpdateManifest, Error>) -> Void
    ) -> URLSessionDataTask {
        let config = makeSessionConfiguration()
        config.timeoutIntervalForRequest = 10
        config.timeoutIntervalForResource = 15
        let session = URLSession(configuration: config)
        var request = URLRequest(url: Self.manifestURL)
        request.cachePolicy = .reloadIgnoringLocalCacheData
        let task = session.dataTask(with: request) { data, response, error in
            let result: Result<UpdateManifest, Error>
            if let error {
                result = .failure(error)
            } else if let http = response as? HTTPURLResponse, (200..<300).contains(http.statusCode), let data {
                result = Result { try UpdateManifest(data: data) }
            } else {
                result = .failure(NSError(domain: "TailRemoteUpdater", code: 1, userInfo: [
                    NSLocalizedDescriptionKey: "Update server returned an unexpected response."
                ]))
            }
            DispatchQueue.main.async {
                completion(result)
            }
        }
        task.resume()
        session.finishTasksAndInvalidate()
        return task
    }

    func downloadWithFallback(
        urls: [URL],
        index: Int,
        lastError: Error?,
        opID: UInt64,
        onProgress: @escaping @Sendable (Double) -> Void,
        completion: @escaping @MainActor (Result<URL, Error>) -> Void
    ) {
        guard operationID == opID else {
            completion(.failure(URLError(.cancelled)))
            return
        }
        guard index < urls.count else {
            let err = lastError ?? NSError(domain: "TailRemoteUpdater", code: 2, userInfo: [
                NSLocalizedDescriptionKey: "No download URL available."
            ])
            completion(.failure(err))
            return
        }
        let url = urls[index]
        let task = downloadSingle(url: url, onProgress: onProgress) { [weak self] result in
            guard let self else {
                if case .success(let dest) = result { try? FileManager.default.removeItem(at: dest) }
                return
            }
            switch result {
            case .success(let dest):
                completion(.success(dest))
            case .failure(let error):
                if let urlError = error as? URLError, urlError.code == .cancelled {
                    completion(.failure(urlError))
                    return
                }
                NSLog("TailRemote updater: download failed from %@ (%@), trying fallback…",
                      url.absoluteString, error.localizedDescription)
                self.downloadWithFallback(
                    urls: urls,
                    index: index + 1,
                    lastError: error,
                    opID: opID,
                    onProgress: onProgress,
                    completion: completion
                )
            }
        }
        activeCancel = { task.cancel() }
    }

    private func downloadSingle(
        url: URL,
        onProgress: @escaping @Sendable (Double) -> Void,
        completion: @escaping @MainActor (Result<URL, Error>) -> Void
    ) -> URLSessionDownloadTask {
        final class ProgressState: @unchecked Sendable {
            let lock = NSLock()
            var lastReport = Date.distantPast
            var observation: NSKeyValueObservation?
        }

        let config = makeSessionConfiguration()
        config.timeoutIntervalForRequest = 15
        config.timeoutIntervalForResource = 300
        let state = ProgressState()
        let session = URLSession(configuration: config)
        let task = session.downloadTask(with: url) { location, response, error in
            state.lock.withLock {
                state.observation?.invalidate()
                state.observation = nil
            }
            let result: Result<URL, Error>
            if let error {
                result = .failure(error)
            } else if let http = response as? HTTPURLResponse, !(200..<300).contains(http.statusCode) {
                result = .failure(NSError(domain: "TailRemoteUpdater", code: 3, userInfo: [
                    NSLocalizedDescriptionKey: "Download failed with HTTP status \(http.statusCode)."
                ]))
            } else if let location {
                let ext = url.lastPathComponent.hasSuffix(".tar.xz") ? "tar.xz" : "zip"
                let dest = FileManager.default.temporaryDirectory
                    .appendingPathComponent("TailRemote-download-\(UUID().uuidString).\(ext)")
                do {
                    try FileManager.default.moveItem(at: location, to: dest)
                    onProgress(1.0)
                    result = .success(dest)
                } catch {
                    result = .failure(error)
                }
            } else {
                result = .failure(NSError(domain: "TailRemoteUpdater", code: 3, userInfo: [
                    NSLocalizedDescriptionKey: "Download did not produce a file."
                ]))
            }
            DispatchQueue.main.async {
                completion(result)
            }
        }
        let obs = task.progress.observe(\.fractionCompleted) { progress, _ in
            guard progress.totalUnitCount > 0 else { return }
            let now = Date()
            let shouldReport = state.lock.withLock { () -> Bool in
                guard now.timeIntervalSince(state.lastReport) >= 0.12 else { return false }
                state.lastReport = now
                return true
            }
            if shouldReport {
                onProgress(min(1.0, progress.fractionCompleted))
            }
        }
        state.lock.withLock { state.observation = obs }
        task.resume()
        session.finishTasksAndInvalidate()
        return task
    }

    @inline(never)
    nonisolated static func verifyAndStageUpdate(
        zipURL: URL, expectedHex: String, installedApp: InstalledAppBundle
    ) throws -> (stageDir: URL, extractedApp: URL) {
        try verifySHA256(fileURL: zipURL, expectedHex: expectedHex)
        let stageDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: stageDir, withIntermediateDirectories: true)
        do {
            let extractedApp = try extractAndVerifyApp(zipURL: zipURL, into: stageDir, installedApp: installedApp)
            return (stageDir, extractedApp)
        } catch {
            try? FileManager.default.removeItem(at: stageDir)
            throw error
        }
    }

    private nonisolated static func verifySHA256(fileURL: URL, expectedHex: String) throws {
        let handle = try FileHandle(forReadingFrom: fileURL)
        defer { try? handle.close() }
        var ctx = CC_SHA256_CTX()
        CC_SHA256_Init(&ctx)
        while autoreleasepool(invoking: {
            let chunk = (try? handle.read(upToCount: 256 * 1024)) ?? Data()
            if chunk.isEmpty { return false }
            chunk.withUnsafeBytes { ptr in
                if let base = ptr.baseAddress {
                    _ = CC_SHA256_Update(&ctx, base, CC_LONG(ptr.count))
                }
            }
            return true
        }) {}
        var digest = [UInt8](repeating: 0, count: Int(CC_SHA256_DIGEST_LENGTH))
        CC_SHA256_Final(&digest, &ctx)
        let actual = digest.map { String(format: "%02x", $0) }.joined()
        guard actual.caseInsensitiveCompare(expectedHex) == .orderedSame else {
            throw NSError(domain: "TailRemoteUpdater", code: 4, userInfo: [
                NSLocalizedDescriptionKey: "Downloaded update failed SHA-256 integrity check."
            ])
        }
    }

    private nonisolated static func extractAndVerifyApp(
        zipURL: URL, into stageDir: URL, installedApp: InstalledAppBundle
    ) throws -> URL {
        let unzip = Process()
        if zipURL.lastPathComponent.hasSuffix(".tar.xz") {
            unzip.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
            unzip.arguments = ["-xJf", zipURL.path, "-C", stageDir.path]
        } else {
            unzip.executableURL = URL(fileURLWithPath: "/usr/bin/ditto")
            unzip.arguments = ["-xk", zipURL.path, stageDir.path]
        }
        try unzip.run()
        unzip.waitUntilExit()
        guard unzip.terminationStatus == 0 else {
            throw NSError(domain: "TailRemoteUpdater", code: 5, userInfo: [
                NSLocalizedDescriptionKey: "Could not extract update archive."
            ])
        }

        let items = try FileManager.default.contentsOfDirectory(at: stageDir, includingPropertiesForKeys: nil)
        guard let newApp = items.first(where: { $0.pathExtension == "app" }) else {
            throw NSError(domain: "TailRemoteUpdater", code: 6, userInfo: [
                NSLocalizedDescriptionKey: "Update archive did not contain TailRemote.app."
            ])
        }
        guard let stagedBundle = InstalledAppBundle.validate(appBundleURL: newApp) else {
            throw NSError(domain: "TailRemoteUpdater", code: 6, userInfo: [
                NSLocalizedDescriptionKey: "Update archive did not contain a valid TailRemote.app bundle."
            ])
        }
        guard SemVer.isNewer(stagedBundle.version, than: installedApp.version) else {
            throw NSError(domain: "TailRemoteUpdater", code: 6, userInfo: [
                NSLocalizedDescriptionKey: "Update archive version \(stagedBundle.version) is not newer than installed version \(installedApp.version)."
            ])
        }

        let verify = Process()
        verify.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
        verify.arguments = ["--verify", "--deep", "--strict", newApp.path]
        try verify.run()
        verify.waitUntilExit()
        guard verify.terminationStatus == 0 else {
            throw NSError(domain: "TailRemoteUpdater", code: 7, userInfo: [
                NSLocalizedDescriptionKey: "Update package failed macOS code signature verification."
            ])
        }

        // If the running app has a real Apple Team ID, require the downloaded update to match it.
        if let currentTeam = codeSigningTeamID(for: installedApp.bundleURL), !currentTeam.isEmpty {
            let nextTeam = codeSigningTeamID(for: newApp)
            guard nextTeam == currentTeam else {
                throw NSError(domain: "TailRemoteUpdater", code: 8, userInfo: [
                    NSLocalizedDescriptionKey: "Update signature Team ID does not match the installed app."
                ])
            }
        }
        return newApp
    }

    private nonisolated static func codeSigningTeamID(for appURL: URL) -> String? {
        let proc = Process()
        let pipe = Pipe()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
        proc.arguments = ["-dv", "--verbose=2", appURL.path]
        proc.standardError = pipe
        proc.standardOutput = Pipe()
        do {
            try proc.run()
            proc.waitUntilExit()
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            let output = String(data: data, encoding: .utf8) ?? ""
            for line in output.split(separator: "\n") {
                if line.hasPrefix("TeamIdentifier=") {
                    let value = line.dropFirst("TeamIdentifier=".count).trimmingCharacters(in: .whitespaces)
                    return value == "not set" ? nil : value
                }
            }
        } catch {}
        return nil
    }

    nonisolated static func checkInstallWritable(for target: InstalledAppBundle) throws {
        let targetApp = target.bundleURL
        let parentDir = targetApp.deletingLastPathComponent()
        let fm = FileManager.default
        guard fm.isWritableFile(atPath: parentDir.path) && fm.isWritableFile(atPath: targetApp.path) else {
            throw NSError(domain: "TailRemoteUpdater", code: 9, userInfo: [
                NSLocalizedDescriptionKey: "Cannot update \(targetApp.lastPathComponent) in \(parentDir.path) without write permission. Move TailRemote.app to ~/Applications or install the update manually."
            ])
        }
    }

    @discardableResult
    nonisolated static func launchSwapHelper(
        newAppURL: URL,
        targetAppURL: URL,
        stageDir: URL,
        pid: Int32 = ProcessInfo.processInfo.processIdentifier,
        relaunchExecutable: String = "/usr/bin/open"
    ) throws -> Process {
        let script = """
        PID="$1";NEW_APP="$2";TARGET_APP="$3";STAGE_DIR="$4";RELAUNCH_BIN="$5"
        cleanup_stage(){
        case "$STAGE_DIR" in /*)
        base=$(/usr/bin/basename -- "$STAGE_DIR" 2>/dev/null || true)
        case "$base" in TailRemote-Update-*)
        [ "$STAGE_DIR" != "/" ] && [ "$STAGE_DIR" != "$TARGET_APP" ] && [ -d "$STAGE_DIR" ] && [ ! -L "$STAGE_DIR" ] && /bin/rm -rf -- "$STAGE_DIR" 2>/dev/null || true
        ;;esac;;esac
        }
        validate_app(){
        app="$1"
        case "$app" in /*.app);;*)return 1;;esac
        base=$(/usr/bin/basename -- "$app" 2>/dev/null || true)
        [ "$base" != ".app" ] || return 1
        [ -d "$app" ] && [ ! -L "$app" ] || return 1
        [ -d "$app/Contents" ] && [ ! -L "$app/Contents" ] || return 1
        [ -d "$app/Contents/MacOS" ] && [ ! -L "$app/Contents/MacOS" ] || return 1
        plist="$app/Contents/Info.plist"
        [ -f "$plist" ] && [ ! -L "$plist" ] || return 1
        bid=$(/usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" "$plist" 2>/dev/null) || return 1
        [ "$bid" = "com.reddawn.tailremote" ] || return 1
        ptype=$(/usr/libexec/PlistBuddy -c "Print :CFBundlePackageType" "$plist" 2>/dev/null) || return 1
        [ "$ptype" = "APPL" ] || return 1
        exec_name=$(/usr/libexec/PlistBuddy -c "Print :CFBundleExecutable" "$plist" 2>/dev/null) || return 1
        case "$exec_name" in ""|"."|".."|*/*)return 1;;esac
        [ -f "$app/Contents/MacOS/$exec_name" ] && [ ! -L "$app/Contents/MacOS/$exec_name" ] || return 1
        return 0
        }
        case "$PID" in ""|*[!0-9]*)cleanup_stage;exit 1;;esac
        [ "$PID" -le 0 ] 2>/dev/null && { cleanup_stage;exit 1; }
        wait_ticks=0
        while /bin/kill -0 "$PID" 2>/dev/null; do
        wait_ticks=$((wait_ticks + 1))
        [ "$wait_ticks" -ge 150 ] && { cleanup_stage;exit 1; }
        /bin/sleep 0.2
        done
        if ! validate_app "$TARGET_APP" || ! validate_app "$NEW_APP"; then cleanup_stage;exit 1; fi
        STAGED_NEXT="${TARGET_APP%.app}.new-$$-$(/usr/bin/uuidgen).app"
        BACKUP="${TARGET_APP}.backup-$$-$(/usr/bin/uuidgen)"
        if [ ! -e "$STAGED_NEXT" ] && [ ! -L "$STAGED_NEXT" ] && [ ! -e "$BACKUP" ] && [ ! -L "$BACKUP" ]; then
        if /usr/bin/ditto "$NEW_APP" "$STAGED_NEXT" 2>/dev/null && validate_app "$STAGED_NEXT"; then
        if /bin/mv -- "$TARGET_APP" "$BACKUP" 2>/dev/null; then
        if [ ! -e "$TARGET_APP" ] && [ ! -L "$TARGET_APP" ] && /bin/mv -- "$STAGED_NEXT" "$TARGET_APP" 2>/dev/null; then
        if "$RELAUNCH_BIN" "$TARGET_APP"; then /bin/rm -rf -- "$BACKUP";cleanup_stage;exit 0; fi
        /bin/rm -rf -- "$TARGET_APP"
        fi
        [ ! -e "$TARGET_APP" ] && [ ! -L "$TARGET_APP" ] && /bin/mv -- "$BACKUP" "$TARGET_APP" 2>/dev/null || true
        fi
        fi
        /bin/rm -rf -- "$STAGED_NEXT" 2>/dev/null || true
        fi
        "$RELAUNCH_BIN" "$TARGET_APP" 2>/dev/null || true
        cleanup_stage
        exit 1
        """
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/bin/sh")
        proc.arguments = [
            "-c", script, "tailremote-updater",
            String(pid), newAppURL.path, targetAppURL.path, stageDir.path, relaunchExecutable
        ]
        try proc.run()
        return proc
    }
}
