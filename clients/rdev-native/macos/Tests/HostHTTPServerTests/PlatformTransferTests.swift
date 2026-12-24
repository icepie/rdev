import AppKit
import Foundation
import XCTest
@testable import TailRemote

@MainActor
final class PlatformTransferTests: XCTestCase {
    private var savedItems: [[NSPasteboard.PasteboardType: Data]] = []

    override func setUp() async throws {
        let pb = NSPasteboard.general
        savedItems = (pb.pasteboardItems ?? []).map { item in
            var map: [NSPasteboard.PasteboardType: Data] = [:]
            for type in item.types {
                if let data = item.data(forType: type) {
                    map[type] = data
                }
            }
            return map
        }
    }

    override func tearDown() async throws {
        let pb = NSPasteboard.general
        pb.clearContents()
        if !savedItems.isEmpty {
            let restored = savedItems.map { map -> NSPasteboardItem in
                let item = NSPasteboardItem()
                for (type, data) in map {
                    item.setData(data, forType: type)
                }
                return item
            }
            pb.writeObjects(restored)
        }
        savedItems = []
    }

    func testPollEmitsClipboardRichForImagePasteboard() throws {
        let transfer = PlatformTransfer()
        var events: [Data] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        let png = Data([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A])
        XCTAssertTrue(pb.setData(png, forType: .png))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        XCTAssertEqual(events[0], Data([0x15]))
        XCTAssertEqual(BinaryControlFrame.decode(events[0]), .clipboardRich)
    }

    func testPollEmitsClipboardRichForHtmlWithImageAndFallbackText() throws {
        let transfer = PlatformTransfer()
        var events: [Data] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        let html = #"hello<b>rich</b><img src="data:image/png;base64,iVBORw0KGgo=">"#
        XCTAssertTrue(pb.setString(html, forType: .html))
        XCTAssertTrue(pb.setString("hellorich", forType: .string))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        XCTAssertEqual(events[0], Data([0x15]))
        XCTAssertEqual(BinaryControlFrame.decode(events[0]), .clipboardRich)
    }

    func testPollEmitsClipboardTextForPlainHtmlWithoutMedia() throws {
        let transfer = PlatformTransfer()
        var events: [Data] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        XCTAssertTrue(pb.setString("<b>hello</b>", forType: .html))
        XCTAssertTrue(pb.setString("hello", forType: .string))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        XCTAssertEqual(BinaryControlFrame.decode(events[0]), .clipboardText(fetch: false, text: "hello"))
    }

    func testSetClipboardContentPreservesHtmlAndTextViaController() async throws {
        let controller = HostController()
        var events: [Data] = []
        controller.transfer.onClipboardEvent = { events.append($0) }

        let html = #"hello<b>rich</b><img src="data:image/png;base64,iVBORw0KGgo=">"#
        let body = try JSONSerialization.data(withJSONObject: ["html": html, "text": "hellorich"])
        let req = HostRequest(
            method: "POST",
            path: "/api/clipboard",
            body: body,
            local: true,
            direct: false,
            directToken: nil,
            clientIP: "127.0.0.1",
            hostHeader: "127.0.0.1"
        )
        let res = await controller.handle(req)
        XCTAssertEqual(res.status, 200)

        let pb = NSPasteboard.general
        XCTAssertEqual(pb.string(forType: .html), html)
        XCTAssertEqual(pb.string(forType: .string), "hellorich")

        // Polling emits no event for the preceding API write.
        controller.transfer.pollPasteboard()
        XCTAssertTrue(events.isEmpty)
    }

    func testPollEmitsMultiFileClipboardBatchAndSkipsDirsAndEmptyFiles() throws {
        let tmp = FileManager.default.temporaryDirectory
            .appendingPathComponent("tailremote-multi-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tmp) }

        let dirURL = tmp.appendingPathComponent("subdir", isDirectory: true)
        try FileManager.default.createDirectory(at: dirURL, withIntermediateDirectories: true)
        let emptyURL = tmp.appendingPathComponent("empty.txt")
        try Data().write(to: emptyURL)
        let file1 = tmp.appendingPathComponent("one.txt")
        try Data("alpha".utf8).write(to: file1)
        let file2 = tmp.appendingPathComponent("two.bin")
        try Data("beta123".utf8).write(to: file2)

        let transfer = PlatformTransfer()
        var events: [Data] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        XCTAssertTrue(pb.writeObjects([dirURL as NSURL, emptyURL as NSURL, file1 as NSURL, file2 as NSURL]))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        guard case .clipboardFile(let files) = BinaryControlFrame.decode(events[0]) else {
            return XCTFail("Expected clipboardFile binary frame")
        }
        XCTAssertEqual(files.count, 2)
        XCTAssertEqual(files[0].name, "one.txt")
        XCTAssertEqual(files[0].size, 5)
        XCTAssertEqual(files[1].name, "two.bin")
        XCTAssertEqual(files[1].size, 7)

        for item in files {
            let entry = try XCTUnwrap(transfer.download(for: item.token))
            XCTAssertEqual(entry.name, item.name)
        }
    }

    func testPollAndClipboardTextSkipConcealedAndTransientPasteboard() throws {
        let transfer = PlatformTransfer()
        var events: [Data] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        for marker in ["org.nspasteboard.ConcealedType", "org.nspasteboard.TransientType"] {
            pb.clearContents()
            let item = NSPasteboardItem()
            item.setString("super-secret-password", forType: .string)
            item.setData(Data(), forType: NSPasteboard.PasteboardType(marker))
            XCTAssertTrue(pb.writeObjects([item]))

            transfer.pollPasteboard()
            XCTAssertTrue(events.isEmpty, "expected \(marker) pasteboard to be skipped")
            XCTAssertEqual(transfer.clipboardText(), "")
        }

        pb.clearContents()
        XCTAssertTrue(pb.setString("plain-after-secret", forType: .string))
        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        XCTAssertEqual(BinaryControlFrame.decode(events[0]), .clipboardText(fetch: false, text: "plain-after-secret"))
        XCTAssertEqual(transfer.clipboardText(), "plain-after-secret")

        pb.clearContents()
        let large = String(repeating: "x", count: 70 * 1024)
        XCTAssertTrue(pb.setString(large, forType: .string))
        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 2)
        XCTAssertEqual(BinaryControlFrame.decode(events[1]), .clipboardText(fetch: true, text: ""))
    }

    func testSanitizeFilenameStripsBidiControlsAndPreservesUnicode() throws {
        XCTAssertEqual(PlatformTransfer.sanitizeFilename("invoice_\u{202E}gpj.exe"), "invoice_gpj.exe")

        let allBidi = "\u{061C}\u{200E}\u{200F}\u{202A}\u{202B}\u{202C}\u{202D}\u{202E}\u{2066}\u{2067}\u{2068}\u{2069}"
        XCTAssertEqual(PlatformTransfer.sanitizeFilename("a\(allBidi)b.txt"), "ab.txt")
        XCTAssertTrue(PlatformTransfer.sanitizeFilename("\u{202E}").hasPrefix("file-"))

        XCTAssertEqual(PlatformTransfer.sanitizeFilename("测试_ملف.txt"), "测试_ملف.txt")
        XCTAssertEqual(PlatformTransfer.sanitizeFilename("photo_🎉_café.png"), "photo_🎉_café.png")

        XCTAssertEqual(
            PlatformTransfer.parseSafeRelativePath("dir/invoice_\u{202E}gpj.exe", percentDecode: false),
            ["dir", "invoice_gpj.exe"]
        )
        XCTAssertEqual(
            PlatformTransfer.parseSafeRelativePath("dir/测试_ملف.txt", percentDecode: false),
            ["dir", "测试_ملف.txt"]
        )
        XCTAssertNil(PlatformTransfer.parseSafeRelativePath("dir/.\u{202E}.", percentDecode: false))
        XCTAssertNil(PlatformTransfer.parseSafeRelativePath("dir/\u{202E}", percentDecode: false))

        let tmp = FileManager.default.temporaryDirectory
            .appendingPathComponent("tailremote-bidi-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tmp) }

        let transfer = PlatformTransfer()
        let r1 = try transfer.createUploadFile(
            filename: "invoice_\u{202E}gpj.exe",
            destination: "downloads",
            baseDirectoryOverride: tmp
        )
        try r1.handle?.close()
        XCTAssertEqual(r1.url.lastPathComponent, "invoice_gpj.exe")

        let r2 = try transfer.createUploadFile(
            filename: "测试_ملف.txt",
            destination: "downloads",
            baseDirectoryOverride: tmp
        )
        try r2.handle?.close()
        XCTAssertEqual(r2.url.lastPathComponent, "测试_ملف.txt")
    }
}
