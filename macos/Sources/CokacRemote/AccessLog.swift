import Foundation

/// An append-only record of who reached this host and when: sign-ins that worked or
/// failed, remote sessions starting and ending, and password changes.
///
/// One event per line, readable as text:
///
///     2026-12-19T21:30:05+09:00 login-ok peer=100.64.0.9
///
/// It never holds a password, a session token, anything typed or shown, or a file name.
/// The file is private to the user (0600 in a 0700 folder). Nothing in it is ever
/// deleted: when it passes `maxBytes` it is set aside under a name that carries the time,
/// `access.log.20261220-213005-123`, and a new file is started. The files set aside stay
/// until the user removes them.
///
/// Because the log only grows, events that someone can cause at will without signing in
/// (a refused sign-in attempt, a refused request) must not be able to grow it without
/// limit. Those go through `recordRepeating`, which writes the first one at once and
/// then at most one line per `repeatInterval` saying how many more there were.
final class AccessLog: @unchecked Sendable {
    /// `~/Library/Logs/CokacRemote/access.log`, where macOS apps keep their logs and
    /// Console.app lists them. `COKACREMOTE_ACCESS_LOG_PATH` overrides it.
    static var defaultURL: URL {
        if let override = ProcessInfo.processInfo.environment["COKACREMOTE_ACCESS_LOG_PATH"], !override.isEmpty {
            return URL(fileURLWithPath: override)
        }
        let library = FileManager.default.urls(for: .libraryDirectory, in: .userDomainMask)[0]
        return library.appendingPathComponent("Logs/CokacRemote/access.log")
    }

    static let shared = AccessLog(url: defaultURL)

    /// One log per file for the life of the process, so that code which only knows the
    /// file's path still shares the count of repeated events.
    static func shared(for url: URL) -> AccessLog {
        registryLock.lock()
        defer { registryLock.unlock() }
        let key = url.standardizedFileURL.path
        if let existing = registry[key] { return existing }
        let log = AccessLog(url: url)
        registry[key] = log
        return log
    }

    private static let registryLock = NSLock()
    private static var registry: [String: AccessLog] = [:]

    /// How many different repeated events are counted separately. Past this they share
    /// one count, so that many callers cannot each claim a line per interval.
    static let maxRepeatKeys = 64

    let url: URL
    private let maxBytes: Int
    private let repeatInterval: TimeInterval
    private let queue = DispatchQueue(label: "com.cokacdir.cokacremote.access-log", qos: .utility)

    /// A repeated event that has had its line and is being counted until the interval
    /// ends. Touched only on `queue`.
    private struct Repeat {
        let event: String
        let fields: [(String, String?)]
        var suppressed = 0
    }
    private var repeats: [String: Repeat] = [:]

    init(url: URL, maxBytes: Int = 1_048_576, repeatInterval: TimeInterval = 60) {
        self.url = url
        self.maxBytes = maxBytes
        self.repeatInterval = repeatInterval
    }

    /// The files set aside when the log grew past `maxBytes`, oldest first. Their names
    /// are the log's name followed by the time they were set aside, so they sort by age;
    /// `access.log.1`, left by versions that kept a single older file, sorts before them.
    private func archives() -> [URL] {
        let folder = url.deletingLastPathComponent()
        let prefix = url.lastPathComponent + "."
        let names = (try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []
        return names.filter { $0.hasPrefix(prefix) }.sorted().map { folder.appendingPathComponent($0) }
    }

    /// A name for the file being set aside that no existing file has.
    private func newArchiveURL(at date: Date = Date()) -> URL {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "yyyyMMdd-HHmmss-SSS"
        let base = url.path + "." + formatter.string(from: date)
        var candidate = base
        var attempt = 1
        while FileManager.default.fileExists(atPath: candidate) {
            candidate = base + "-" + String(format: "%04d", attempt)
            attempt += 1
        }
        return URL(fileURLWithPath: candidate)
    }

    /// Records one event. Returns at once; the write happens on a background queue.
    /// Fields with a nil or empty value are left out.
    func record(_ event: String, _ fields: KeyValuePairs<String, String?> = [:], at date: Date = Date()) {
        let line = Self.line(date: date, event: event, fields: fields)
        queue.async { [self] in append(line) }
    }

    /// Records an event that can be caused over and over without signing in. The first
    /// is written at once. Further ones with the same event and fields, leaving out the
    /// fields named in `ignoring`, are only counted, and written as one line with
    /// `repeated=<count>` when `repeatInterval` has passed, for as long as they keep
    /// coming. So such an event costs at most one line per interval, however often it
    /// happens, and how often it happened is still on record.
    func recordRepeating(
        _ event: String, _ fields: KeyValuePairs<String, String?> = [:], ignoring: Set<String> = [], at date: Date = Date()
    ) {
        let all = fields.map { ($0.key, $0.value) }
        let counted = all.filter { !ignoring.contains($0.0) }
        let ownKey = ([event] + counted.map { $0.0 + "=" + ($0.1 ?? "") }).joined(separator: "\u{1F}")
        queue.async { [self] in
            var key = ownKey
            var kept = counted
            if repeats[key] == nil, repeats.count >= Self.maxRepeatKeys {
                // Too many different ones at once: count the rest together.
                key = event
                kept = [("detail", "from many sources")]
            }
            if repeats[key] != nil {
                repeats[key]?.suppressed += 1
                return
            }
            repeats[key] = Repeat(event: event, fields: kept)
            append(Self.line(date: date, event: event, fields: all))
            scheduleRepeatSummary(for: key)
        }
    }

    private func scheduleRepeatSummary(for key: String) {
        queue.asyncAfter(deadline: .now() + repeatInterval) { [self] in
            guard let entry = repeats[key] else { return }
            guard entry.suppressed > 0 else {
                repeats[key] = nil
                return
            }
            append(Self.repeatLine(entry, within: repeatInterval))
            repeats[key]?.suppressed = 0
            scheduleRepeatSummary(for: key)
        }
    }

    private static func repeatLine(_ entry: Repeat, within interval: TimeInterval) -> String {
        let count: [(String, String?)] = [
            ("repeated", String(entry.suppressed)), ("within", String(Int(interval.rounded(.up))) + "s")
        ]
        return line(date: Date(), event: entry.event, fields: entry.fields + count)
    }

    /// Waits until everything recorded so far is on disk. Before the process ends, pass
    /// `writingRepeats` so that the count of repeated events still being collected is
    /// written too; at other times that would turn every repeat back into a line.
    func flush(writingRepeats: Bool = false) {
        queue.sync {
            guard writingRepeats else { return }
            for (key, entry) in repeats where entry.suppressed > 0 {
                append(Self.repeatLine(entry, within: repeatInterval))
                repeats[key]?.suppressed = 0
            }
        }
    }

    /// The newest `count` lines, oldest first, read back through the files set aside as
    /// far as needed.
    func tail(_ count: Int) -> [String] {
        queue.sync {
            guard count > 0 else { return [] }
            var lines: [String] = []
            for file in (archives() + [url]).reversed() {
                guard let text = try? String(contentsOf: file, encoding: .utf8) else { continue }
                lines.insert(
                    contentsOf: text.split(separator: "\n", omittingEmptySubsequences: true).map(String.init), at: 0)
                if lines.count >= count { break }
            }
            return Array(lines.suffix(count))
        }
    }

    // MARK: - Formatting

    static func line(date: Date, event: String, fields: KeyValuePairs<String, String?>) -> String {
        line(date: date, event: event, fields: fields.map { ($0.key, $0.value) })
    }

    static func line(date: Date, event: String, fields: [(String, String?)]) -> String {
        var parts = [timestamp(date), clean(event, limit: 40)]
        for (key, value) in fields {
            guard let value, !value.isEmpty else { continue }
            parts.append("\(clean(key, limit: 24))=\(quoted(clean(value, limit: 200)))")
        }
        return parts.joined(separator: " ")
    }

    private static func timestamp(_ date: Date) -> String {
        let formatter = ISO8601DateFormatter()
        formatter.formatOptions = [.withInternetDateTime]
        formatter.timeZone = .current
        return formatter.string(from: date)
    }

    /// Keeps a value on one line: remote names come from other machines, so control
    /// characters, including line breaks, are replaced before they reach the file.
    private static func clean(_ text: String, limit: Int) -> String {
        var out = ""
        out.reserveCapacity(min(text.count, limit))
        for scalar in text.unicodeScalars.prefix(limit) {
            let isControl = scalar.value < 0x20 || scalar.value == 0x7F || (0x80...0x9F).contains(scalar.value)
                || scalar.value == 0x2028 || scalar.value == 0x2029
            out.unicodeScalars.append(isControl ? "?" : scalar)
        }
        return out
    }

    private static func quoted(_ value: String) -> String {
        guard value.contains(where: { $0 == " " || $0 == "\"" || $0 == "=" }) else { return value }
        return "\"" + value.replacingOccurrences(of: "\"", with: "'") + "\""
    }

    // MARK: - File

    private func append(_ line: String) {
        let manager = FileManager.default
        let data = Data((line + "\n").utf8)
        do {
            try manager.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true,
                                        attributes: [.posixPermissions: 0o700])
            let size = ((try? manager.attributesOfItem(atPath: url.path))?[.size] as? NSNumber)?.intValue ?? 0
            if size > 0, size + data.count > maxBytes {
                // Set the full file aside. It is never deleted.
                try manager.moveItem(at: url, to: newArchiveURL())
            }
            if !manager.fileExists(atPath: url.path) {
                guard manager.createFile(atPath: url.path, contents: nil, attributes: [.posixPermissions: 0o600]) else {
                    throw CocoaError(.fileWriteUnknown)
                }
            }
            let handle = try FileHandle(forWritingTo: url)
            defer { try? handle.close() }
            try handle.seekToEnd()
            try handle.write(contentsOf: data)
        } catch {
            NSLog("CokacRemote access log: %@", error.localizedDescription)
        }
    }
}
