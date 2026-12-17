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

    private func decodeEvent(_ json: String) throws -> [String: Any] {
        let data = Data(json.utf8)
        return try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
    }

    func testPollEmitsClipboardRichForImagePasteboard() throws {
        let transfer = PlatformTransfer()
        var events: [String] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        // Minimal 1x1 PNG header bytes
        let png = Data([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A])
        XCTAssertTrue(pb.setData(png, forType: .png))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        let payload = try decodeEvent(events[0])
        XCTAssertEqual(payload["type"] as? String, "clipboard-rich")
    }

    func testPollEmitsClipboardRichForHtmlWithImageAndFallbackText() throws {
        let transfer = PlatformTransfer()
        var events: [String] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        let html = #"hello<b>rich</b><img src="data:image/png;base64,iVBORw0KGgo=">"#
        XCTAssertTrue(pb.setString(html, forType: .html))
        XCTAssertTrue(pb.setString("hellorich", forType: .string))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        let payload = try decodeEvent(events[0])
        XCTAssertEqual(payload["type"] as? String, "clipboard-rich")
        XCTAssertNil(payload["text"])
    }

    func testPollEmitsClipboardTextForPlainHtmlWithoutMedia() throws {
        let transfer = PlatformTransfer()
        var events: [String] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        XCTAssertTrue(pb.setString("<b>hello</b>", forType: .html))
        XCTAssertTrue(pb.setString("hello", forType: .string))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        let payload = try decodeEvent(events[0])
        XCTAssertEqual(payload["type"] as? String, "clipboard-text")
        XCTAssertEqual(payload["text"] as? String, "hello")
    }

    func testSetClipboardContentPreservesHtmlAndTextViaController() async throws {
        let controller = HostController()
        var events: [String] = []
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
        var events: [String] = []
        transfer.onClipboardEvent = { events.append($0) }

        let pb = NSPasteboard.general
        pb.clearContents()
        XCTAssertTrue(pb.writeObjects([dirURL as NSURL, emptyURL as NSURL, file1 as NSURL, file2 as NSURL]))

        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        let payload = try decodeEvent(events[0])
        XCTAssertEqual(payload["type"] as? String, "clipboard-file")
        XCTAssertEqual(payload["name"] as? String, "one.txt")
        let files = try XCTUnwrap(payload["files"] as? [[String: Any]])
        XCTAssertEqual(files.count, 2)
        XCTAssertEqual(files[0]["name"] as? String, "one.txt")
        XCTAssertEqual(files[1]["name"] as? String, "two.bin")

        for item in files {
            let token = try XCTUnwrap(item["token"] as? String)
            let entry = try XCTUnwrap(transfer.download(for: token))
            XCTAssertEqual(entry.name, item["name"] as? String)
        }
    }

    func testPollAndClipboardTextSkipConcealedAndTransientPasteboard() throws {
        let transfer = PlatformTransfer()
        var events: [String] = []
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

        // Normal text copied immediately afterward syncs cleanly.
        pb.clearContents()
        XCTAssertTrue(pb.setString("plain-after-secret", forType: .string))
        transfer.pollPasteboard()
        XCTAssertEqual(events.count, 1)
        let payload = try decodeEvent(events[0])
        XCTAssertEqual(payload["type"] as? String, "clipboard-text")
        XCTAssertEqual(payload["text"] as? String, "plain-after-secret")
        XCTAssertEqual(transfer.clipboardText(), "plain-after-secret")
    }
}
