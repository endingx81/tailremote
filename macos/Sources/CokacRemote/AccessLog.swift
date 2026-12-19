import Foundation

/// An append-only record of who reached this host and when: sign-ins that worked or
/// failed, remote sessions starting and ending, and password changes.
///
/// One event per line, readable as text:
///
///     2026-12-19T21:30:05+09:00 login-ok peer=100.64.0.9
///
/// It never holds a password, a session token, anything typed or shown, or a file name.
/// The file is private to the user (0600 in a 0700 folder) and is kept small: when it
/// passes `maxBytes` it becomes `access.log.1`, replacing the previous one.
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

    let url: URL
    private let maxBytes: Int
    private let queue = DispatchQueue(label: "com.cokacdir.cokacremote.access-log", qos: .utility)

    init(url: URL, maxBytes: Int = 1_048_576) {
        self.url = url
        self.maxBytes = maxBytes
    }

    private var previousURL: URL { url.appendingPathExtension("1") }

    /// Records one event. Returns at once; the write happens on a background queue.
    /// Fields with a nil or empty value are left out.
    func record(_ event: String, _ fields: KeyValuePairs<String, String?> = [:], at date: Date = Date()) {
        let line = Self.line(date: date, event: event, fields: fields)
        queue.async { [self] in append(line) }
    }

    /// Waits until everything recorded so far is on disk.
    func flush() {
        queue.sync {}
    }

    /// The newest `count` lines, oldest first, read across the rotated file too.
    func tail(_ count: Int) -> [String] {
        queue.sync {
            guard count > 0 else { return [] }
            var lines: [String] = []
            for file in [previousURL, url] {
                guard let text = try? String(contentsOf: file, encoding: .utf8) else { continue }
                lines.append(contentsOf: text.split(separator: "\n", omittingEmptySubsequences: true).map(String.init))
            }
            return Array(lines.suffix(count))
        }
    }

    // MARK: - Formatting

    static func line(date: Date, event: String, fields: KeyValuePairs<String, String?>) -> String {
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
                try? manager.removeItem(at: previousURL)
                try manager.moveItem(at: url, to: previousURL)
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
