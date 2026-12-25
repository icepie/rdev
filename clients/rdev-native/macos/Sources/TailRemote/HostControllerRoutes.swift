import AppKit
import ApplicationServices

extension HostController {
    private static let supportedFrameRates = [30, 60, 90, 120]

    private static func normalizeClientIP(_ raw: String?) -> String? {
        guard let raw else { return nil }
        let normalized = DirectNetwork.normalizeMappedIPv4(raw).lowercased()
        return normalized.isEmpty ? nil : normalized
    }

    func authorizeSessionAccess(_ req: HostRequest, sessionID: String) throws {
        if req.local { return }
        let callerIP = Self.normalizeClientIP(req.clientIP)
        if media.sessionAccess(sessionID: sessionID, callerIP: callerIP, direct: req.direct) == .forbidden {
            throw PlatformError("Session access denied.", status: 403)
        }
    }

    @inline(never)
    func handleSyncRoute(_ req: HostRequest) throws -> Any? {
        switch (req.method, req.path) {
        case ("GET", "/api/device"):
            var devicePayload: [String: Any] = [
                "service": "nx",
                "name": deviceName,
                "deviceType": Self.localDeviceType,
                "viewing": media.hasViewer(address: req.clientIP),
            ]
            if !req.direct {
                devicePayload["lan"] = WakeOnLAN.activeLANInterfaces().map(\.dictionary)
            }
            return devicePayload
        case ("GET", "/api/control-state"):
            return ["viewing": media.hasViewer(address: req.clientIP)]
        case ("POST", "/api/control-state"):
            media.endViewers(address: req.clientIP)
            return ["viewing": false]
        case ("POST", "/api/update/install"):
            guard AppUpdater.shared.installAvailableForRemote() else {
                throw PlatformError("No update available.", status: 409)
            }
            return ["update": AppUpdater.shared.remoteStatusPayload()]
        case ("DELETE", let p) where p.hasPrefix("/api/sessions/"):
            let sessionID = String(p.dropFirst("/api/sessions/".count))
            try authorizeSessionAccess(req, sessionID: sessionID)
            media.close(sessionID: sessionID)
            return [:] as [String: String]
        case ("GET", "/api/clipboard"):
            return ["text": transfer.clipboardText()]
        default:
            return nil
        }
    }

    @inline(never)
    func buildStatusPayload(_ req: HostRequest, sessions: [[String: Any]], system: PlatformStatusCache.Snapshot) -> [String: Any] {
        let localLANs = WakeOnLAN.activeLANInterfaces()
        var status: [String: Any] = [
            "name": deviceName,
            "platform": "macos",
            "url": access?.url.absoluteString as Any,
            "sameDevice": isSameDeviceRequest(req),
            "networkError": networkError as Any, "displayError": displayError as Any,
            "screenRecording": system.screenRecording,
            "accessibility": AXIsProcessTrusted(),
            "launchAtLogin": system.launchAtLogin,
            "connections": media.sessionCount, "sessions": sessions,
            "displays": displays.list(),
            "codecs": media.supportedCodecs, "localSettings": req.local,
            "update": AppUpdater.shared.remoteStatusPayload(),
            "direct": directStatusPayload(includeToken: req.local),
            "lan": localLANs.map(\.dictionary)
        ]
        if !req.direct && !req.rdevTunnel {
            let wakeable = wakeablePeersPayload(localLANs: localLANs)
            if !wakeable.isEmpty { status["wakeablePeers"] = wakeable }
        }
        if let error = media.lastSessionError { status["lastSessionError"] = error }
        return status
    }

    @inline(never)
    func handleWake(_ req: HostRequest) async throws -> Any {
        guard !req.direct else { throw PlatformError("Tailnet access required.", status: 403) }
        let body = try JSONObject.decode(req.body)
        let localName = deviceName
        if req.local, let peerQuery = try JSONObject.optString(body, "peer"), !peerQuery.isEmpty {
            let cached = WakeOnLAN.findCachedPeer(matching: peerQuery)
            let targetInterfaces = WakeOnLAN.resolveInterfaces(for: peerQuery, cached: cached)
            if !targetInterfaces.isEmpty {
                let localLANs = WakeOnLAN.activeLANInterfaces()
                let hasLocalMatch = targetInterfaces.contains {
                    WakeOnLAN.matchesSubnet(interfaces: localLANs, subnet: $0.subnet, ip: $0.ip)
                }
                let accessPeers = access?.peers
                let result: WakeResult = try await withCheckedThrowingContinuation { cont in
                    DispatchQueue.global(qos: .userInitiated).async {
                        let discovered = hasLocalMatch ? [] : ((try? PeerDiscovery.discoverSync(recent: [:], nodes: accessPeers)) ?? [])
                        cont.resume(with: Result {
                            try WakeOnLAN.wakeInterfaces(
                                targetInterfaces, onlinePeers: discovered, localDeviceName: localName, localLANs: localLANs
                            )
                        })
                    }
                }
                return ["ok": true, "mac": result.mac, "via": result.via, "relayed": result.relayed]
            } else if let mac = WakeOnLAN.normalizeMAC(peerQuery) {
                try WakeOnLAN.sendMagicPacket(mac: mac, broadcast: nil)
                return ["ok": true, "mac": mac, "via": localName, "relayed": false]
            } else {
                throw PlatformError("No cached MAC address found for '\(peerQuery)'.", status: 404)
            }
        }
        guard let rawMAC = body["mac"] as? String, let mac = WakeOnLAN.normalizeMAC(rawMAC) else {
            throw PlatformError("Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.", status: 400)
        }
        try WakeOnLAN.sendMagicPacket(mac: mac, broadcast: try JSONObject.optString(body, "broadcast"))
        return ["ok": true, "mac": mac, "via": localName, "relayed": false]
    }

    @inline(never)
    func parseDirectPost(_ req: HostRequest) throws -> (enabled: Bool?, port: UInt16?, rotateToken: Bool) {
        guard req.local else { throw PlatformError("Local access required.", status: 403) }
        let body = try JSONObject.decode(req.body)
        let enabled = try JSONObject.optBool(body, "enabled")
        let rotateToken = try JSONObject.optBool(body, "rotateToken") == true
        var portValue: UInt16?
        if let p = try JSONObject.optInt(body, "port") {
            guard (1024...65535).contains(p) else {
                throw PlatformError("Direct port must be between 1024 and 65535.", status: 400)
            }
            portValue = UInt16(p)
        }
        return (enabled, portValue, rotateToken)
    }

    private struct ParsedOffer {
        let sdp: String
        let display: CGDirectDisplayID
        let fps: Int
        let audio: Bool
        let maxBitrateMbps: Int?
        let showCursor: Bool
        let codec: String?
        let preferredCodec: String?
        let hevcLevel: Int?
        let maxCaptureSize: (width: Int, height: Int)?
        let trace: Bool
        let switchDirection: Bool
        let clientID: String?
    }

    @inline(never)
    private func parseOffer(_ req: HostRequest) throws -> ParsedOffer {
        PlatformPower.wakeDisplay()
        let o = try JSONObject.decode(req.body)
        guard let sdp = o["sdp"] as? String,
              let displayID = o["displayID"] as? String,
              let fps = JSONObject.int(o, "fps"),
              let audio = JSONObject.bool(o, "audio") else {
            throw PlatformError("Invalid offer payload.", status: 400)
        }
        guard let display = displays.resolve(displayID) else {
            throw PlatformError("This display is unavailable.", status: 404)
        }
        guard Self.supportedFrameRates.contains(fps) else {
            throw PlatformError("Unsupported frame rate.", status: 400)
        }
        let maxBitrateMbps = try JSONObject.optInt(o, "maxBitrateMbps")
        let showCursor = try JSONObject.optBool(o, "showCursor") == true
        let codec = try JSONObject.optString(o, "codec")
        let preferredCodec = try JSONObject.optString(o, "preferredCodec")
        let hevcLevel = try JSONObject.optInt(o, "hevcLevel")
            .flatMap { $0 >= CaptureLimits.minHEVCLevel ? $0 : nil }
        let rawMaxWidth = try JSONObject.optInt(o, "maxWidth")
        let rawMaxHeight = try JSONObject.optInt(o, "maxHeight")
        let maxCaptureSize: (width: Int, height: Int)? =
            if let mw = rawMaxWidth, let mh = rawMaxHeight, mw > 0, mh > 0 {
                (width: max(320, mw), height: max(320, mh))
            } else {
                nil
            }
        let trace = try JSONObject.optBool(o, "trace") == true
        let switchDirection = (try JSONObject.optBool(o, "switchDirection") == true) && !req.direct
        let rawClientID = try JSONObject.optString(o, "clientId")?.trimmingCharacters(in: .whitespacesAndNewlines)
        let clientID: String? = rawClientID.flatMap { $0.isEmpty ? nil : String($0.prefix(64)) }
        return ParsedOffer(
            sdp: sdp, display: display, fps: fps, audio: audio,
            maxBitrateMbps: maxBitrateMbps, showCursor: showCursor,
            codec: codec, preferredCodec: preferredCodec, hevcLevel: hevcLevel,
            maxCaptureSize: maxCaptureSize, trace: trace, switchDirection: switchDirection,
            clientID: clientID
        )
    }

    @inline(never)
    func handleOffer(_ req: HostRequest) async throws -> Any {
        if req.direct {
            guard directConfig.enabled, req.directToken == directConfig.token else {
                throw PlatformError("Direct access has expired.", status: 401)
            }
        }
        guard !isSameDeviceRequest(req) else {
            throw PlatformError("This is your own Mac. Choose another desktop from the NX menu.", status: 409)
        }
        do {
            let parsed = try parseOffer(req)
            let hostIPs: [String]
            let viewer: TSAccess.Node?
            if req.rdevTunnel {
                let addresses = (access?.addresses ?? []) + DirectNetwork.interfaces().map(\.address)
                hostIPs = addresses.isEmpty ? ["127.0.0.1"] : Array(NSOrderedSet(array: addresses)) as? [String] ?? addresses
                viewer = nil
            } else if req.direct {
                guard let hostIP = DirectNetwork.resolveHostIP(hostHeader: req.hostHeader, clientIP: req.clientIP) else {
                    throw PlatformError("No active IPv4 interface available for Direct Network.", status: 500)
                }
                hostIPs = [hostIP]
                viewer = nil
            } else {
                let link: TSAccess.Link
                if let cached = try access?.cachedLink(from: req.clientIP) {
                    link = cached
                } else {
                    link = try await withCheckedThrowingContinuation { cont in
                        TSAccess.link(from: req.clientIP) { cont.resume(with: $0) }
                    }
                }
                hostIPs = link.hostIPs
                viewer = link.viewer
            }
            let result = try await media.answer(
                sdp: parsed.sdp, displayID: parsed.display, fps: parsed.fps,
                maxBitrateMbps: parsed.maxBitrateMbps, showCursor: parsed.showCursor,
                codec: parsed.codec, preferredCodec: parsed.preferredCodec, hevcLevel: parsed.hevcLevel,
                maxCaptureSize: parsed.maxCaptureSize, audio: parsed.audio,
                hostIPs: hostIPs, viewer: viewer, direct: req.direct, rdevTunnel: req.rdevTunnel,
                ownerClientIP: Self.normalizeClientIP(req.clientIP),
                switchDirection: parsed.switchDirection, clientID: parsed.clientID, trace: parsed.trace
            )
            return ["sessionID": result.sessionID, "sdp": result.sdp]
        } catch {
            media.lastSessionError = error.localizedDescription
            throw error
        }
    }

    @inline(never)
    func handleSessionPost(_ req: HostRequest) async throws -> Any {
        let parts = req.path.split(separator: "/")
        guard parts.count == 4 else { throw PlatformError("Unknown endpoint.", status: 404) }
        let sessionID = String(parts[2])
        let action = parts[3]
        guard action == "audio" || action == "stream" || action == "display" else {
            throw PlatformError("Unknown endpoint.", status: 404)
        }
        try authorizeSessionAccess(req, sessionID: sessionID)
        let body = try JSONObject.decode(req.body)
        if action == "audio" {
            guard let sdp = body["sdp"] as? String else {
                throw PlatformError("Invalid audio offer.", status: 400)
            }
            guard let answer = try await media.enableAudio(sessionID: sessionID, sdp: sdp) else {
                throw PlatformError("Session closed.", status: 404)
            }
            return ["sdp": answer]
        } else if action == "stream" || action == "display" {
            let targetDisplay: CGDirectDisplayID?
            if action == "display" {
                guard let requested = try JSONObject.optString(body, "displayId"),
                      let resolved = displays.resolve(requested) else {
                    throw PlatformError("Display not found.", status: 404)
                }
                targetDisplay = resolved
            } else {
                targetDisplay = nil
            }
            let maxBitrateMbps = try JSONObject.optInt(body, "maxBitrateMbps")
            let updateBitrate = try JSONObject.optBool(body, "updateBitrate") == true
            let fps = try JSONObject.optInt(body, "fps")
            let showCursor = try JSONObject.optBool(body, "showCursor")
            if let fps, !Self.supportedFrameRates.contains(fps) {
                throw PlatformError("Unsupported frame rate.", status: 400)
            }
            let ok: Bool
            if let targetDisplay {
                ok = try await media.switchDisplay(
                    sessionID: sessionID, displayID: targetDisplay,
                    maxBitrateMbps: maxBitrateMbps, updateBitrate: updateBitrate,
                    fps: fps, showCursor: showCursor
                )
            } else {
                ok = try await media.updateStream(
                    sessionID: sessionID, maxBitrateMbps: maxBitrateMbps,
                    updateBitrate: updateBitrate, fps: fps, showCursor: showCursor
                )
            }
            guard ok else { throw PlatformError("Session closed.", status: 404) }
            return [:] as [String: String]
        }
        throw PlatformError("Unknown endpoint.", status: 404)
    }

    @inline(never)
    func handleDropTarget(_ req: HostRequest) async throws -> Any {
        let x: Double?, y: Double?, displayParam: String?
        if req.method == "POST" {
            let payload = try JSONObject.decode(req.body)
            x = JSONObject.double(payload, "x")
            y = JSONObject.double(payload, "y")
            displayParam = payload["display"] as? String
        } else {
            x = req.query["x"].flatMap(Double.init)
            y = req.query["y"].flatMap(Double.init)
            displayParam = req.query["display"]
        }
        guard let normX = x, let normY = y, normX.isFinite, normY.isFinite else {
            throw PlatformError("Supply finite x and y coordinates.", status: 400)
        }
        let displayID = displayParam.flatMap { displays.resolve($0) } ?? CGMainDisplayID()
        let probed = await dropProbe.probe(normX: normX, normY: normY, displayID: displayID)
        if probed.kind == "folder", let folderPath = probed.path {
            transfer.registerProbedFolder(folderPath)
        }
        return probed.jsonObject
    }

    @inline(never)
    func handleClipboardPost(_ req: HostRequest) async throws -> Any {
        let payload = try JSONObject.decode(req.body)
        let html = payload["html"] as? String
        let text = payload["text"] as? String
        if html != nil || text != nil {
            try transfer.setClipboardContent(text: text, html: html)
            return [:] as [String: String]
        }
        guard let files = payload["files"] as? [String] else {
            throw PlatformError("Expected clipboard text, html, or files.", status: 400)
        }
        if payload["paste"] as? Bool == true,
           let normX = JSONObject.double(payload, "x"),
           let normY = JSONObject.double(payload, "y"),
           normX.isFinite, normY.isFinite {
            let resolved = try transfer.resolveClipboardFiles(files)
            let displayID = (payload["display"] as? String).flatMap { displays.resolve($0) } ?? CGMainDisplayID()
            let result = await nativeFileDrag.performDropWithFallback(
                urls: resolved.map(\.url),
                at: normX,
                normY: normY,
                displayID: displayID
            ) { [weak self] in
                guard let self else { return false }
                self.transfer.writeClipboardFiles(resolved)
                return await self.pasteAtAction(normX, normY, displayID)
            }
            if result.pending {
                return ["pasted": false, "dropped": false, "pending": true]
            }
            return ["pasted": result.pasted, "dropped": result.dropped]
        }
        try transfer.setClipboardFiles(files)
        return [:] as [String: String]
    }

    private func runDisplayMutation(_ body: () async throws -> Void) async throws {
        let hadPendingRestore = restoreTask != nil
        await waitForCancelledDisplayRestore()
        do {
            try await body()
        } catch {
            if hadPendingRestore && media.sessionCount == 0 && restoreTask == nil { scheduleDisplayRestore() }
            throw error
        }
    }

    @inline(never)
    func handleDisplaysPost(_ req: HostRequest) async throws -> Any {
        let v = try JSONObject.decode(req.body)
        guard let width = JSONObject.int(v, "width"),
              let height = JSONObject.int(v, "height"),
              let hiDPI = JSONObject.bool(v, "hiDPI") else {
            throw PlatformError("Supply width, height and hiDPI.", status: 400)
        }
        let refreshRate = try JSONObject.optDouble(v, "refreshRate")
        if let refreshRate, refreshRate <= 0 {
            throw PlatformError("Invalid refreshRate.", status: 400)
        }
        _ = try PlatformDisplays.validatedVirtualLogicalSize(width: width, height: height, hiDPI: hiDPI)
        try await runDisplayMutation {
            try await displays.setVirtual(width: width, height: height, hiDPI: hiDPI, refreshRate: refreshRate)
        }
        displayError = nil
        guard let id = displays.resolve("virtual"), let row = displays.row(id) else {
            throw PlatformError("The virtual display is unavailable.", status: 500)
        }
        return row
    }

    @inline(never)
    func handleDisplayDelete(_ req: HostRequest) async throws -> Any {
        let id = String(req.path.dropFirst("/api/displays/".count))
        guard displays.list().contains(where: { $0["isVirtual"] as? Bool == true && $0["id"] as? String == id }) else {
            throw PlatformError("Virtual display not found.", status: 404)
        }
        try await runDisplayMutation {
            try displays.removeVirtual()
        }
        return [:] as [String: String]
    }

    @inline(never)
    func handleDisplayModePost(_ req: HostRequest) async throws -> Any {
        let path = req.path.split(separator: "/")
        guard path.count == 4, let id = displays.resolve(String(path[2])) else {
            throw PlatformError("This display is unavailable.", status: 404)
        }
        let mode = try JSONObject.decode(req.body)
        let isRestore = try JSONObject.optBool(mode, "restore") == true
        let refreshRate = try JSONObject.optDouble(mode, "refreshRate")
        if let refreshRate, refreshRate <= 0 {
            throw PlatformError("Invalid refreshRate.", status: 400)
        }
        let target: (width: Int, height: Int, hiDPI: Bool)?
        if isRestore {
            target = nil
        } else if let width = try JSONObject.optInt(mode, "width"),
                  let height = try JSONObject.optInt(mode, "height"),
                  let hiDPI = try JSONObject.optBool(mode, "hiDPI") {
            guard width > 0, height > 0 else {
                throw PlatformError("The display size must be positive.", status: 400)
            }
            if id == displays.resolve("virtual") {
                _ = try PlatformDisplays.validatedVirtualLogicalSize(width: width, height: height, hiDPI: hiDPI)
            }
            target = (width, height, hiDPI)
        } else {
            throw PlatformError("Supply width, height and hiDPI, or request restore.", status: 400)
        }
        try await runDisplayMutation {
            if let target {
                try await displays.match(
                    id,
                    width: target.width,
                    height: target.height,
                    hiDPI: target.hiDPI,
                    refreshRate: refreshRate
                )
            } else {
                try await displays.restoreMode(id)
            }
        }
        await media.refreshDisplayGeometry(displayID: id)
        guard let row = displays.row(id) else { throw PlatformError("This display is unavailable.", status: 404) }
        return row
    }
}
