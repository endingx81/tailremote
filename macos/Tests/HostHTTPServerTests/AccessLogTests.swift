import Foundation
import XCTest
@testable import CokacRemote

final class AccessLogTests: XCTestCase {
    private var root: URL!

    override func setUp() {
        root = FileManager.default.temporaryDirectory.appendingPathComponent("CokacRemote-access-log-\(UUID().uuidString)")
    }

    override func tearDown() {
        try? FileManager.default.removeItem(at: root)
    }

    func testLineKeepsOneEventOnOneLineAndDropsEmptyFields() {
        let date = Date(timeIntervalSince1970: 1_797_683_405)
        let plain = AccessLog.line(date: date, event: "login-ok", fields: ["peer": "100.64.0.9", "name": nil, "empty": ""])
        XCTAssertTrue(plain.hasSuffix(" login-ok peer=100.64.0.9"), plain)

        let quoted = AccessLog.line(date: date, event: "session-start", fields: ["name": "Kim's \"Mac\" mini", "x": "a=b"])
        XCTAssertTrue(quoted.hasSuffix(" session-start name=\"Kim's 'Mac' mini\" x=\"a=b\""), quoted)

        // A device name is chosen by another machine and must not be able to forge a line.
        let hostile = AccessLog.line(date: date, event: "e\nvil", fields: ["name": "x\nINJECTED login-ok\r\u{2028}"])
        XCTAssertFalse(hostile.contains("\n"))
        XCTAssertFalse(hostile.contains("\r"))
        XCTAssertFalse(hostile.contains("\u{2028}"))
    }

    func testFileIsPrivateRotatesAndTailsAcrossBothFiles() throws {
        let url = root.appendingPathComponent("logs/access.log")
        let log = AccessLog(url: url, maxBytes: 400)
        for index in 0..<12 {
            log.record("login-failed", ["peer": "100.64.0.\(index)", "n": String(index)])
        }
        log.flush()

        let manager = FileManager.default
        let fileMode = try XCTUnwrap(manager.attributesOfItem(atPath: url.path)[.posixPermissions] as? NSNumber)
        let folderMode = try XCTUnwrap(
            manager.attributesOfItem(atPath: url.deletingLastPathComponent().path)[.posixPermissions] as? NSNumber)
        XCTAssertEqual(fileMode.intValue, 0o600)
        XCTAssertEqual(folderMode.intValue, 0o700)

        let current = try String(contentsOf: url, encoding: .utf8)
        let rotated = try String(contentsOf: url.appendingPathExtension("1"), encoding: .utf8)
        XCTAssertLessThanOrEqual(current.utf8.count, 400)
        XCTAssertLessThanOrEqual(rotated.utf8.count, 400)

        let tail = log.tail(5)
        XCTAssertEqual(tail.count, 5)
        XCTAssertTrue(try XCTUnwrap(tail.first).hasSuffix("n=7"))
        XCTAssertTrue(try XCTUnwrap(tail.last).hasSuffix("n=11"))
        XCTAssertTrue(log.tail(0).isEmpty)
        XCTAssertTrue(AccessLog(url: root.appendingPathComponent("missing.log")).tail(3).isEmpty)
    }

    func testConcurrentWritersKeepWholeLines() {
        let log = AccessLog(url: root.appendingPathComponent("access.log"))
        DispatchQueue.concurrentPerform(iterations: 200) { index in
            log.record("session-start", ["id": String(index), "peer": "100.64.0.1"])
        }
        log.flush()
        let lines = log.tail(1000)
        XCTAssertEqual(lines.count, 200)
        XCTAssertTrue(lines.allSatisfy { $0.contains(" session-start id=") && $0.hasSuffix("peer=100.64.0.1") })
    }
}
