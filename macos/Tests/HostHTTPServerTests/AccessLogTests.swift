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

    func testNothingIsEverDeletedAndTailReadsBackThroughEveryFile() throws {
        let url = root.appendingPathComponent("logs/access.log")
        let log = AccessLog(url: url, maxBytes: 400)
        for index in 0..<30 {
            log.record("login-failed", ["peer": "100.64.0.\(index)", "n": String(index)])
        }
        log.flush()

        let manager = FileManager.default
        let fileMode = try XCTUnwrap(manager.attributesOfItem(atPath: url.path)[.posixPermissions] as? NSNumber)
        let folderMode = try XCTUnwrap(
            manager.attributesOfItem(atPath: url.deletingLastPathComponent().path)[.posixPermissions] as? NSNumber)
        XCTAssertEqual(fileMode.intValue, 0o600)
        XCTAssertEqual(folderMode.intValue, 0o700)

        // The full files are set aside, each private and within the size, and all stay.
        let folder = url.deletingLastPathComponent()
        let setAside = try manager.contentsOfDirectory(atPath: folder.path).filter { $0.hasPrefix("access.log.") }.sorted()
        XCTAssertGreaterThanOrEqual(setAside.count, 2)
        for name in setAside + ["access.log"] {
            let path = folder.appendingPathComponent(name).path
            let attributes = try manager.attributesOfItem(atPath: path)
            XCTAssertEqual((attributes[.posixPermissions] as? NSNumber)?.intValue, 0o600, name)
            XCTAssertLessThanOrEqual((attributes[.size] as? NSNumber)?.intValue ?? .max, 400, name)
        }
        // Every line written is still there, in order.
        let everything = log.tail(1000)
        XCTAssertEqual(everything.count, 30)
        for (index, line) in everything.enumerated() {
            XCTAssertTrue(line.hasSuffix("n=\(index)"), line)
        }
        // A file left by a version that kept one older file is read as the oldest.
        try Data("2026-01-01T00:00:00+09:00 login-ok peer=100.64.0.1 n=legacy\n".utf8)
            .write(to: url.appendingPathExtension("1"))
        XCTAssertTrue(try XCTUnwrap(log.tail(1000).first).hasSuffix("n=legacy"))
        XCTAssertEqual(log.tail(1000).count, 31)

        let tail = log.tail(5)
        XCTAssertEqual(tail.count, 5)
        XCTAssertTrue(try XCTUnwrap(tail.first).hasSuffix("n=25"))
        XCTAssertTrue(try XCTUnwrap(tail.last).hasSuffix("n=29"))
        XCTAssertTrue(log.tail(0).isEmpty)
        XCTAssertTrue(AccessLog(url: root.appendingPathComponent("missing.log")).tail(3).isEmpty)
    }

    /// The events in a log, without their timestamps.
    private func events(_ log: AccessLog) -> [String] {
        log.tail(1000).map { String($0.split(separator: " ", maxSplits: 1).last ?? "") }
    }

    func testAnEventRepeatedAtWillCostsOneLineAndIsStillCounted() {
        let log = AccessLog(url: root.appendingPathComponent("access.log"), repeatInterval: 0.5)
        log.record("login-ok", ["peer": "100.64.0.9"])
        for attempt in 0..<2000 {
            log.recordRepeating("login-blocked", ["peer": "100.64.0.66", "retry-after": String(attempt % 64)],
                                ignoring: ["retry-after"])
        }
        log.recordRepeating("login-blocked", ["peer": "100.64.0.67", "retry-after": "3"], ignoring: ["retry-after"])
        log.flush()
        XCTAssertEqual(events(log), [
            "login-ok peer=100.64.0.9",
            "login-blocked peer=100.64.0.66 retry-after=0",
            "login-blocked peer=100.64.0.67 retry-after=3"
        ])

        // When the interval ends, how many more there were is written as one line, and
        // an event that was not repeated adds nothing.
        Thread.sleep(forTimeInterval: 1.5)
        log.flush()
        XCTAssertEqual(events(log), [
            "login-ok peer=100.64.0.9",
            "login-blocked peer=100.64.0.66 retry-after=0",
            "login-blocked peer=100.64.0.67 retry-after=3",
            "login-blocked peer=100.64.0.66 repeated=1999 within=1s"
        ])

        // After a quiet interval the next one is written in full again.
        log.recordRepeating("login-blocked", ["peer": "100.64.0.66", "retry-after": "9"], ignoring: ["retry-after"])
        log.recordRepeating("login-blocked", ["peer": "100.64.0.66", "retry-after": "8"], ignoring: ["retry-after"])
        log.flush(writingRepeats: true)
        XCTAssertEqual(Array(events(log).suffix(2)), [
            "login-blocked peer=100.64.0.66 retry-after=9",
            "login-blocked peer=100.64.0.66 repeated=1 within=1s"
        ])
    }

    func testManyDifferentRepeatedEventsShareOneCount() {
        let log = AccessLog(url: root.appendingPathComponent("access.log"), repeatInterval: 60)
        for source in 0..<(AccessLog.maxRepeatKeys + 200) {
            log.recordRepeating("login-failed", ["peer": "100.64.1.\(source)"])
        }
        log.flush()
        // One line for each of the first sources, one for all the rest together.
        XCTAssertEqual(events(log).count, AccessLog.maxRepeatKeys + 1)
        log.flush(writingRepeats: true)
        XCTAssertEqual(events(log).last, "login-failed detail=\"from many sources\" repeated=199 within=60s")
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
