import Foundation
import os
import XCTest
@testable import TailRemote

extension HostHTTPServerTests {
    func testHTTPTransferPacerStateMachine() {
        let clock = OSAllocatedUnfairLock<UInt64>(initialState: 10_000_000_000)
        let pacer = HTTPTransferPacer(nowNs: { clock.withLock { $0 } })

        // Idle: no active sessions -> congestion is ignored, zero cap and zero delay.
        XCTAssertEqual(pacer.currentCapBytesPerSec, 0)
        XCTAssertEqual(pacer.reserveDelayNs(bytes: 65536), 0)
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, 0)
        XCTAssertEqual(pacer.reserveDelayNs(bytes: 65536), 0)

        // Active session starts uncongested (zero cap, zero delay).
        pacer.sessionStarted()
        XCTAssertEqual(pacer.currentCapBytesPerSec, 0)
        XCTAssertEqual(pacer.reserveDelayNs(bytes: 65536), 0)

        // First congestion sets initial yield cap (2 MB/s).
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.initialYieldCapBytesPerSec)

        // Cooldown (500 ms) prevents burst collapse.
        clock.withLock { $0 += 100_000_000 }
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.initialYieldCapBytesPerSec)
        clock.withLock { $0 += 399_000_000 }
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.initialYieldCapBytesPerSec)

        // After >= 500 ms cooldown, repeated congestion halves down to the 512 KB/s floor.
        clock.withLock { $0 += 1_000_000 } // +500 ms since initial adjust
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, 1024 * 1024)

        clock.withLock { $0 += 500_000_000 }
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.minYieldCapBytesPerSec)

        // Further congestion stays clamped at the 512 KB/s floor.
        clock.withLock { $0 += 500_000_000 }
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.minYieldCapBytesPerSec)

        // Pacing delay at 512 KB/s for 64 KB chunks (~125 ms per chunk, unclamped across concurrent reservations).
        let d1 = pacer.reserveDelayNs(bytes: 65536)
        let d2 = pacer.reserveDelayNs(bytes: 65536)
        let d3 = pacer.reserveDelayNs(bytes: 65536)
        XCTAssertGreaterThan(d1, 0)
        XCTAssertGreaterThan(d2, d1)
        XCTAssertGreaterThan(d3, HTTPTransferPacer.maxSingleWaitNs)

        // Calm recovery: < 2s calm does not ramp yet.
        clock.withLock { $0 += 1_900_000_000 }
        _ = pacer.reserveDelayNs(bytes: 1)
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.minYieldCapBytesPerSec)

        // At 2.0s calm, ramps 1.5x per second until >= 32 MB/s releases to 0 (unlimited).
        clock.withLock { $0 += 100_000_000 }
        _ = pacer.reserveDelayNs(bytes: 1)
        XCTAssertEqual(pacer.currentCapBytesPerSec, (HTTPTransferPacer.minYieldCapBytesPerSec * 3) / 2)

        var previousCap = pacer.currentCapBytesPerSec
        var steps = 0
        while pacer.currentCapBytesPerSec > 0 && steps < 30 {
            clock.withLock { $0 += HTTPTransferPacer.recoveryStepIntervalNs }
            let delay = pacer.reserveDelayNs(bytes: 1)
            let nextCap = pacer.currentCapBytesPerSec
            if nextCap == 0 {
                XCTAssertEqual(delay, 0)
            } else {
                XCTAssertGreaterThan(nextCap, previousCap)
                previousCap = nextCap
            }
            steps += 1
        }
        XCTAssertEqual(pacer.currentCapBytesPerSec, 0, "pacer must release back to unlimited after calm period")
        XCTAssertEqual(pacer.reserveDelayNs(bytes: 65536), 0)

        // Idle calm recovery: 60s of calm idle time immediately recovers cap to 0 on the very next call.
        pacer.noteCongestion()
        clock.withLock { $0 += 500_000_000 }
        pacer.noteCongestion()
        clock.withLock { $0 += 500_000_000 }
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.minYieldCapBytesPerSec)
        clock.withLock { $0 += 60_000_000_000 }
        XCTAssertEqual(pacer.reserveDeadlineNs(bytes: 65536), 0)
        XCTAssertEqual(pacer.currentCapBytesPerSec, 0, "60s idle calm must recover to unlimited in one call")

        // Multiple sessions: cap persists until the last session ends, then resets immediately.
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.initialYieldCapBytesPerSec)
        pacer.sessionStarted() // 2 active sessions
        pacer.sessionEnded()   // 1 active session
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.initialYieldCapBytesPerSec)
        pacer.sessionEnded()   // 0 active sessions -> immediate reset
        XCTAssertEqual(pacer.currentCapBytesPerSec, 0)
        XCTAssertEqual(pacer.reserveDelayNs(bytes: 65536), 0)

        // Extra sessionEnded clamps cleanly at 0.
        pacer.sessionEnded()
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, 0)
    }

    func testHTTPTransferPacerEightConcurrentStreamsRespectFloorCap() async throws {
        let clockOffset = OSAllocatedUnfairLock<UInt64>(initialState: 0)
        let pacer = HTTPTransferPacer(nowNs: {
            DispatchTime.now().uptimeNanoseconds &+ clockOffset.withLock { $0 }
        })

        // Drive cap down to the 512 KiB/s floor immediately using the clock offset.
        pacer.sessionStarted()
        pacer.noteCongestion() // 2 MiB/s
        clockOffset.withLock { $0 += HTTPTransferPacer.decreaseCooldownNs }
        pacer.noteCongestion() // 1 MiB/s
        clockOffset.withLock { $0 += HTTPTransferPacer.decreaseCooldownNs }
        pacer.noteCongestion() // 512 KiB/s floor
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.minYieldCapBytesPerSec)

        // 8 concurrent streams x 2 chunks x 64 KiB = 1024 KiB total.
        // At 512 KiB/s, aggregate throughput must stay tightly bounded near 512 KiB/s (~2.0s), never 4x.
        let streams = 8
        let chunksPerStream = 2
        let chunkBytes = 64 * 1024
        let totalBytes = streams * chunksPerStream * chunkBytes

        let start = DispatchTime.now().uptimeNanoseconds
        try await withThrowingTaskGroup(of: Void.self) { group in
            for _ in 0..<streams {
                group.addTask {
                    for _ in 0..<chunksPerStream {
                        try await pacer.pace(bytes: chunkBytes)
                    }
                }
            }
            try await group.waitForAll()
        }
        let elapsedSec = Double(DispatchTime.now().uptimeNanoseconds - start) / 1_000_000_000.0
        let aggregateKiBs = (Double(totalBytes) / 1024.0) / max(elapsedSec, 0.0001)
        print(String(format: "[HTTPTransferPacer 8-Stream Floor] 1024 KiB across 8 concurrent streams: %.1f KiB/s (%.3fs, cap=512 KiB/s)", aggregateKiBs, elapsedSec))
        XCTAssertGreaterThan(elapsedSec, 1.6, "8 concurrent streams at 512 KiB/s must wait ~2.0s for 1 MiB")
        XCTAssertLessThan(aggregateKiBs, 650.0, "8 concurrent streams must stay bounded near 512 KiB/s cap")
    }

    func testHTTPTransferPacerBenchmarkUncongestedAndCongestedYield() async throws {
        let pacer = HTTPTransferPacer()
        let directory = uploads!
        let downloadURL = root.appendingPathComponent("bench-download.bin")
        try await withServer(
            downloadLookup: { token in token == "bench" ? (downloadURL, "bench.bin") : nil },
            pacer: pacer
        ) { benchServer, benchPort in
            let benchOrigin = "http://127.0.0.1:\(benchPort)"

            let config = URLSessionConfiguration.ephemeral
            config.httpMaximumConnectionsPerHost = 8
            config.httpAdditionalHeaders = [LocalKeyStore.headerName: benchServer.localKey]
            let session = URLSession(configuration: config)
            defer { session.invalidateAndCancel() }

            // Phase 1: Uncongested baseline (32 MB download + 32 MB upload).
            let baselineSize = 32 * 1024 * 1024
            let baselineData = payload(baselineSize)
            let baselineDigest = digest(baselineData)
            let uploadSource = root.appendingPathComponent("bench-upload-32m.bin")
            try baselineData.write(to: downloadURL)
            try baselineData.write(to: uploadSource)

            let dlStart = DispatchTime.now().uptimeNanoseconds
            let (dlFile, dlResp) = try await session.download(from: URL(string: "\(benchOrigin)/api/files/download?token=bench")!)
            defer { try? FileManager.default.removeItem(at: dlFile) }
            let dlSec = Double(DispatchTime.now().uptimeNanoseconds - dlStart) / 1_000_000_000.0
            XCTAssertEqual((dlResp as? HTTPURLResponse)?.statusCode, 200)
            XCTAssertEqual(digest(try Data(contentsOf: dlFile)), baselineDigest)

            var upReq = URLRequest(url: URL(string: "\(benchOrigin)/api/files/upload")!)
            upReq.httpMethod = "POST"
            upReq.setValue(benchOrigin, forHTTPHeaderField: "Origin")
            upReq.setValue("bench-up-32m.bin", forHTTPHeaderField: "X-Filename")
            let ulStart = DispatchTime.now().uptimeNanoseconds
            let (ulRespData, ulResp) = try await session.upload(for: upReq, fromFile: uploadSource)
            let ulSec = Double(DispatchTime.now().uptimeNanoseconds - ulStart) / 1_000_000_000.0
            XCTAssertEqual((ulResp as? HTTPURLResponse)?.statusCode, 200)
            let ulJson = try XCTUnwrap(JSONSerialization.jsonObject(with: ulRespData) as? [String: Any])
            XCTAssertEqual(ulJson["size"] as? Int, baselineSize)
            XCTAssertEqual(digest(try Data(contentsOf: directory.appendingPathComponent("bench-up-32m.bin"))), baselineDigest)

            let dlMBs = (Double(baselineSize) / (1024 * 1024)) / max(dlSec, 0.0001)
            let ulMBs = (Double(baselineSize) / (1024 * 1024)) / max(ulSec, 0.0001)
            print(String(format: "[HTTPTransferPacer Bench] Uncongested 32MB: download=%.1f MB/s (%.3fs), upload=%.1f MB/s (%.3fs)", dlMBs, dlSec, ulMBs, ulSec))
            XCTAssertGreaterThan(dlMBs, 30.0, "uncongested download should run at full loopback speed")
            XCTAssertGreaterThan(ulMBs, 30.0, "uncongested upload should run at full loopback speed")

            // Phase 2: Congested yield (active session + congestion -> 2 MB/s cap across concurrent upload + download).
            let yieldSize = 2 * 1024 * 1024
            let yieldData = payload(yieldSize)
            let yieldDigest = digest(yieldData)
            let yieldUploadSource = root.appendingPathComponent("bench-upload-2m.bin")
            try yieldData.write(to: downloadURL)
            try yieldData.write(to: yieldUploadSource)

            pacer.sessionStarted()
            pacer.noteCongestion()
            XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.initialYieldCapBytesPerSec)

            let yieldStart = DispatchTime.now().uptimeNanoseconds
            async let yieldDownload: (URL, URLResponse) = session.download(from: URL(string: "\(benchOrigin)/api/files/download?token=bench")!)
            var yieldUpReq = URLRequest(url: URL(string: "\(benchOrigin)/api/files/upload")!)
            yieldUpReq.httpMethod = "POST"
            yieldUpReq.setValue(benchOrigin, forHTTPHeaderField: "Origin")
            yieldUpReq.setValue("bench-up-2m.bin", forHTTPHeaderField: "X-Filename")
            let frozenYieldUpReq = yieldUpReq
            async let yieldUpload: (Data, URLResponse) = session.upload(for: frozenYieldUpReq, fromFile: yieldUploadSource)

            let (yDlFile, yDlResp) = try await yieldDownload
            defer { try? FileManager.default.removeItem(at: yDlFile) }
            let (yUlData, yUlResp) = try await yieldUpload
            let yieldSec = Double(DispatchTime.now().uptimeNanoseconds - yieldStart) / 1_000_000_000.0

            XCTAssertEqual((yDlResp as? HTTPURLResponse)?.statusCode, 200)
            XCTAssertEqual((yUlResp as? HTTPURLResponse)?.statusCode, 200)
            XCTAssertEqual(digest(try Data(contentsOf: yDlFile)), yieldDigest)
            let yUlJson = try XCTUnwrap(JSONSerialization.jsonObject(with: yUlData) as? [String: Any])
            XCTAssertEqual(yUlJson["size"] as? Int, yieldSize)
            XCTAssertEqual(digest(try Data(contentsOf: directory.appendingPathComponent("bench-up-2m.bin"))), yieldDigest)

            let aggregateMB = Double(yieldSize * 2) / (1024 * 1024)
            let aggregateMBs = aggregateMB / max(yieldSec, 0.0001)
            print(String(format: "[HTTPTransferPacer Bench] Congested 2MB+2MB concurrent: aggregate=%.2f MB/s (%.3fs, cap=2.00 MB/s)", aggregateMBs, yieldSec))
            XCTAssertGreaterThan(yieldSec, 1.2, "congested 4 MB aggregate at 2 MB/s cap must be paced")
            XCTAssertLessThan(aggregateMBs, 3.5, "congested aggregate rate must stay bounded near 2 MB/s cap")

            // Phase 3: Session ends -> immediate reset to unlimited full speed.
            pacer.sessionEnded()
            XCTAssertEqual(pacer.currentCapBytesPerSec, 0)

            let recoverySize = 16 * 1024 * 1024
            let recoveryData = payload(recoverySize)
            try recoveryData.write(to: downloadURL)
            let recStart = DispatchTime.now().uptimeNanoseconds
            let (recFile, recResp) = try await session.download(from: URL(string: "\(benchOrigin)/api/files/download?token=bench")!)
            defer { try? FileManager.default.removeItem(at: recFile) }
            let recSec = Double(DispatchTime.now().uptimeNanoseconds - recStart) / 1_000_000_000.0
            XCTAssertEqual((recResp as? HTTPURLResponse)?.statusCode, 200)
            XCTAssertEqual(digest(try Data(contentsOf: recFile)), digest(recoveryData))
            let recMBs = (Double(recoverySize) / (1024 * 1024)) / max(recSec, 0.0001)
            print(String(format: "[HTTPTransferPacer Bench] Post-sessionEnded recovery 16MB: download=%.1f MB/s (%.3fs)", recMBs, recSec))
            XCTAssertGreaterThan(recMBs, 30.0, "ending session must immediately restore full transfer speed")
        }
    }

    func testHTTPTransferPacerConcurrentMultiConnectionStress() async throws {
        let clockOffset = OSAllocatedUnfairLock<UInt64>(initialState: 0)
        let pacer = HTTPTransferPacer(nowNs: {
            DispatchTime.now().uptimeNanoseconds &+ clockOffset.withLock { $0 }
        })
        let directory = uploads!
        let downloadURL = root.appendingPathComponent("stress-download.bin")
        try await withServer(
            downloadLookup: { token in token == "stress" ? (downloadURL, "stress.bin") : nil },
            pacer: pacer
        ) { stressServer, stressPort in
            let stressOrigin = "http://127.0.0.1:\(stressPort)"

            let chunkSize = 1024 * 1024 // 1 MB per stream (6 MB total across 6 concurrent streams)
            let sharedPayload = payload(chunkSize)
            let expectedDigest = digest(sharedPayload)
            try sharedPayload.write(to: downloadURL)
            let uploadSource = root.appendingPathComponent("stress-upload-1m.bin")
            try sharedPayload.write(to: uploadSource)

            let config = URLSessionConfiguration.ephemeral
            config.httpMaximumConnectionsPerHost = 12
            config.httpAdditionalHeaders = [LocalKeyStore.headerName: stressServer.localKey]
            let session = URLSession(configuration: config)
            defer { session.invalidateAndCancel() }

            // Toggle session & congestion lifecycle concurrently while 6 transfers run.
            let toggleTask = Task {
                pacer.sessionStarted()
                pacer.noteCongestion()
                try? await Task.sleep(for: .milliseconds(60))
                clockOffset.withLock { $0 += HTTPTransferPacer.decreaseCooldownNs }
                pacer.noteCongestion() // halves to 1 MB/s
                try? await Task.sleep(for: .milliseconds(60))
                pacer.sessionEnded()   // releases to unlimited
            }

            let start = DispatchTime.now().uptimeNanoseconds
            try await withThrowingTaskGroup(of: Int.self) { group in
                for i in 0..<6 {
                    let isUpload = (i % 2 == 0)
                    group.addTask {
                        if isUpload {
                            let name = "stress-up-\(i).bin"
                            var req = URLRequest(url: URL(string: "\(stressOrigin)/api/files/upload")!)
                            req.httpMethod = "POST"
                            req.setValue(stressOrigin, forHTTPHeaderField: "Origin")
                            req.setValue(name, forHTTPHeaderField: "X-Filename")
                            let (data, resp) = try await session.upload(for: req, fromFile: uploadSource)
                            XCTAssertEqual((resp as? HTTPURLResponse)?.statusCode, 200)
                            let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
                            XCTAssertEqual(json["size"] as? Int, chunkSize)
                            XCTAssertEqual(digest(try Data(contentsOf: directory.appendingPathComponent(name))), expectedDigest)
                            return chunkSize
                        } else {
                            let (file, resp) = try await session.download(from: URL(string: "\(stressOrigin)/api/files/download?token=stress")!)
                            defer { try? FileManager.default.removeItem(at: file) }
                            XCTAssertEqual((resp as? HTTPURLResponse)?.statusCode, 200)
                            let downloaded = try Data(contentsOf: file)
                            XCTAssertEqual(downloaded.count, chunkSize)
                            XCTAssertEqual(digest(downloaded), expectedDigest)
                            return downloaded.count
                        }
                    }
                }
                var totalBytes = 0
                for try await bytes in group {
                    totalBytes += bytes
                }
                XCTAssertEqual(totalBytes, chunkSize * 6)
            }
            await toggleTask.value
            let elapsed = Double(DispatchTime.now().uptimeNanoseconds - start) / 1_000_000_000.0
            let avgMBs = (Double(chunkSize * 6) / (1024 * 1024)) / max(elapsed, 0.0001)
            print(String(format: "[HTTPTransferPacer Stress] 6 concurrent streams (3 up + 3 down, 6MB total) with live congestion toggling: %.2f MB/s (%.3fs)", avgMBs, elapsed))
            XCTAssertEqual(pacer.currentCapBytesPerSec, 0)
        }
    }

    func testStopUnblocksCongestedPacedTransfer() async throws {
        let clockOffset = OSAllocatedUnfairLock<UInt64>(initialState: 0)
        let pacer = HTTPTransferPacer(nowNs: {
            DispatchTime.now().uptimeNanoseconds &+ clockOffset.withLock { $0 }
        })
        pacer.sessionStarted()
        pacer.noteCongestion()
        clockOffset.withLock { $0 += HTTPTransferPacer.decreaseCooldownNs }
        pacer.noteCongestion()
        clockOffset.withLock { $0 += HTTPTransferPacer.decreaseCooldownNs }
        pacer.noteCongestion()
        XCTAssertEqual(pacer.currentCapBytesPerSec, HTTPTransferPacer.minYieldCapBytesPerSec)

        // Pre-seed ~6s of pacer debt so the very first paced chunk enters a multi-second wait.
        let seededDelay = pacer.reserveDelayNs(bytes: 3 * 1024 * 1024)
        XCTAssertGreaterThan(seededDelay, 4_000_000_000)

        let downloadURL = root.appendingPathComponent("stop-paced.bin")
        try payload(256 * 1024).write(to: downloadURL)
        try await withServer(
            downloadLookup: { token in token == "stoptest" ? (downloadURL, "stop-paced.bin") : nil },
            pacer: pacer
        ) { stopServer, stopPort in
            let client = try TCPClient(port: stopPort)
            defer { client.close() }
            try client.write("GET /api/files/download?token=stoptest HTTP/1.1\r\nHost: 127.0.0.1:\(stopPort)\r\n\(LocalKeyStore.headerName): \(stopServer.localKey)\r\n\r\n")
            XCTAssertTrue(client.readable(milliseconds: 1000))
            XCTAssertEqual(try client.response(head: true).status, 200)
            // Give the server task a moment to enter pacer.pace(bytes:).
            try await Task.sleep(for: .milliseconds(30))

            let stopStart = DispatchTime.now().uptimeNanoseconds
            await stopServer.stop()
            let stopSec = Double(DispatchTime.now().uptimeNanoseconds - stopStart) / 1_000_000_000.0
            XCTAssertLessThan(stopSec, 0.5, "stop() must cancel sleeping pacer tasks immediately instead of waiting ~6s")
        }
    }

    func testRelativePathAndTransferIdSanitization() {
        XCTAssertTrue(PlatformTransfer.isValidTransferId("tr-1234_ABCD"))
        XCTAssertTrue(PlatformTransfer.isValidTransferId(String(repeating: "x", count: 48)))
        XCTAssertFalse(PlatformTransfer.isValidTransferId(""))
        XCTAssertFalse(PlatformTransfer.isValidTransferId(String(repeating: "x", count: 49)))
        XCTAssertFalse(PlatformTransfer.isValidTransferId("../escape"))
        XCTAssertFalse(PlatformTransfer.isValidTransferId("a/b"))
        XCTAssertFalse(PlatformTransfer.isValidTransferId("a.b"))

        XCTAssertEqual(PlatformTransfer.parseSafeRelativePath("MyFolder/sub/file.txt"), ["MyFolder", "sub", "file.txt"])
        XCTAssertEqual(
            PlatformTransfer.parseSafeRelativePath("My%20Folder/caf%C3%A9.png"),
            ["My Folder", "café.png"]
        )
        XCTAssertEqual(
            PlatformTransfer.parseSafeRelativePath((0..<32).map { "d\($0)" }.joined(separator: "/"))?.count,
            32
        )

        // Reject traversal, absolute paths, backslashes, colons, control chars, excessive depth
        for bad in [
            "", "/", ".", "..", "../secret.txt", "a/../b.txt", "a/./b.txt",
            "%2e%2e/secret.txt", "/etc/passwd", "a//b.txt", "a/b/",
            "a\\b.txt", "C:file.txt", "a:b.txt", "bad%00.txt", "bad%0A.txt",
            (0..<33).map { "d\($0)" }.joined(separator: "/")
        ] {
            XCTAssertNil(PlatformTransfer.parseSafeRelativePath(bad), "Should reject: \(bad)")
        }
    }

    func testRelativePathAndTransferIdUploadHeaders() throws {
        let body = Data("nested folder payload".utf8)
        let resp = try request(
            "/api/files/upload",
            method: "POST",
            headers: [
                "Origin": origin,
                "X-Filename": "file.txt",
                "X-Relative-Path": "My%20Folder/sub/file.txt",
                "X-Transfer-Id": "job_42-abc",
                "X-Destination": "clipboard",
            ],
            body: body
        )
        XCTAssertEqual(resp.status, 200)
        XCTAssertEqual(resp.json["name"] as? String, "file.txt")
        XCTAssertEqual(resp.json["path"] as? String, "job_42-abc/My Folder/sub/file.txt")
        XCTAssertEqual(resp.json["destination"] as? String, "clipboard")
        XCTAssertEqual(resp.json["size"] as? Int, body.count)
        let saved = uploads.appendingPathComponent("job_42-abc/My Folder/sub/file.txt")
        XCTAssertEqual(try Data(contentsOf: saved), body)

        // Traversal attempt must be rejected with 400
        let badResp = try request(
            "/api/files/upload",
            method: "POST",
            headers: [
                "Origin": origin,
                "X-Filename": "evil.txt",
                "X-Relative-Path": "../evil.txt",
                "X-Destination": "downloads",
            ],
            body: body
        )
        XCTAssertEqual(badResp.status, 400)
    }

    func testDirectoryEntryUploadAndFolderCollisionReservation() throws {
        let body1 = Data("drop 1 file".utf8)
        let body2 = Data("drop 2 file".utf8)

        // Drop 1: file + nested empty directory under Project/
        let r1File = try request(
            "/api/files/upload",
            method: "POST",
            headers: [
                "Origin": origin,
                "X-Filename": "a.txt",
                "X-Relative-Path": "Project/a.txt",
                "X-Transfer-Id": "drop-1",
                "X-Destination": "downloads",
            ],
            body: body1
        )
        XCTAssertEqual(r1File.status, 200)
        XCTAssertEqual(r1File.json["path"] as? String, "Project/a.txt")

        let r1Empty = try request(
            "/api/files/upload",
            method: "POST",
            headers: [
                "Origin": origin,
                "X-Filename": "empty",
                "X-Entry-Type": "directory",
                "X-Relative-Path": "Project/empty",
                "X-Transfer-Id": "drop-1",
                "X-Destination": "downloads",
            ],
            body: Data()
        )
        XCTAssertEqual(r1Empty.status, 200)
        XCTAssertEqual(r1Empty.json["name"] as? String, "empty")
        XCTAssertEqual(r1Empty.json["path"] as? String, "Project/empty")
        XCTAssertEqual(r1Empty.json["size"] as? Int, 0)
        var isDir: ObjCBool = false
        XCTAssertTrue(FileManager.default.fileExists(atPath: uploads.appendingPathComponent("Project/empty").path, isDirectory: &isDir))
        XCTAssertTrue(isDir.boolValue)

        // Drop 2 (independent transferId) with same folder name "Project" must reserve "Project (1)"
        let r2File = try request(
            "/api/files/upload",
            method: "POST",
            headers: [
                "Origin": origin,
                "X-Filename": "a.txt",
                "X-Relative-Path": "Project/a.txt",
                "X-Transfer-Id": "drop-2",
                "X-Destination": "downloads",
            ],
            body: body2
        )
        XCTAssertEqual(r2File.status, 200)
        XCTAssertEqual(r2File.json["path"] as? String, "Project (1)/a.txt")

        let r2Empty = try request(
            "/api/files/upload",
            method: "POST",
            headers: [
                "Origin": origin,
                "X-Filename": "empty",
                "X-Entry-Type": "directory",
                "X-Relative-Path": "Project/empty",
                "X-Transfer-Id": "drop-2",
                "X-Destination": "downloads",
            ],
            body: Data()
        )
        XCTAssertEqual(r2Empty.status, 200)
        XCTAssertEqual(r2Empty.json["path"] as? String, "Project (1)/empty")
        isDir = false
        XCTAssertTrue(FileManager.default.fileExists(atPath: uploads.appendingPathComponent("Project (1)/empty").path, isDirectory: &isDir))
        XCTAssertTrue(isDir.boolValue)
        XCTAssertEqual(try Data(contentsOf: uploads.appendingPathComponent("Project/a.txt")), body1)
        XCTAssertEqual(try Data(contentsOf: uploads.appendingPathComponent("Project (1)/a.txt")), body2)
    }
}
