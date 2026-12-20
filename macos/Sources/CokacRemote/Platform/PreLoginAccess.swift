import CPasswordAuth
import Darwin
import Foundation
import Security

/// Remote access at the macOS login window, before anyone has logged in.
///
/// The ordinary host is a login item, so it only exists once a user is logged in. To
/// reach a Mac that has just restarted, a second copy of the host is started by launchd
/// in the login window's own session (`CokacRemote --prelogin`, see `PreLoginHost`). It
/// runs as root, offers only the screen and input, and quits as soon as a user logs in,
/// when the ordinary host takes over.
///
/// That copy cannot read the user's settings or ask Tailscale who it is, so the user's
/// host hands it what it needs ahead of time: the remote password verifier, this Mac's
/// HTTPS address and its tailnet addresses. Both the launchd job and that saved state
/// live in root-owned system folders, and only the root daemon (the same one Remote
/// Unlock uses) writes them, on request from the signed app.
///
/// The job does not run the app from where the user installed it: that place can be
/// written by the user (and anything running as the user), and whatever sits there
/// would be run as root. The daemon instead keeps its own copy in a folder only root
/// can enter, and uses it only after checking that it carries this app's signature.
enum PreLoginAccess {
    static let agentLabel = "com.cokacdir.cokacremote.prelogin"

    struct Paths {
        var agentPlist: URL
        var state: URL
        /// The daemon's own copy of the app, inside a folder only root can enter.
        var appCopy: URL
        /// Sign-ins and sessions at the login window. Root-owned.
        var accessLog: URL

        static let system = Paths(
            agentPlist: URL(fileURLWithPath: "/Library/LaunchAgents/\(PreLoginAccess.agentLabel).plist"),
            state: URL(fileURLWithPath: "/Library/Application Support/CokacRemote/prelogin.json"),
            // ".noindex" keeps Spotlight, and so the app list, away from the second copy.
            appCopy: URL(fileURLWithPath: "/Library/Application Support/CokacRemote/PreLogin.noindex/CokacRemote.app"),
            accessLog: PreLoginAccess.accessLogURL
        )
    }

    static let executableRelativePath = "Contents/MacOS/CokacRemote"

    /// Where the daemon gets the app from and how it tells a genuine copy from a
    /// replaced one. Tests supply their own.
    struct Source {
        var bundle: URL?
        var isGenuine: (URL) -> Bool
        /// A value that is equal for two bundles exactly when they are the same build.
        var identity: (URL) -> Data?
        /// Whether the proof sent along with a request shows that an administrator has
        /// just typed their password for it (see `AdminAuthorization`).
        var provesAdministrator: (String?) -> Bool
    }

    /// Sign-ins and sessions at the login window. Root-owned; `cokacremote log` reads it
    /// through the daemon.
    static let accessLogURL = URL(fileURLWithPath: "/Library/Logs/CokacRemote/prelogin-access.log")

    /// Whether the login window job is installed. Readable by any user.
    static var isEnabled: Bool { isEnabled(paths: .system) }

    static func isEnabled(paths: Paths) -> Bool {
        FileManager.default.fileExists(atPath: paths.agentPlist.path)
    }

    // MARK: - Saved state

    /// What the login window host needs, checked on the way in and on the way out so
    /// that neither a confused client nor a damaged file can feed it something else.
    struct State: Equatable {
        let record: String
        let url: URL
        let addresses: [String]

        init?(record: String, url: String, addresses: [String]) {
            guard !record.isEmpty, record.utf8.count < Int(TR_AUTH_RECORD_CAP), !record.utf8.contains(0),
                  tr_password_record_valid(record),
                  let url = PreLoginAccess.validatedURL(url),
                  !addresses.isEmpty, addresses.count <= 8,
                  addresses.allSatisfy(PreLoginAccess.isIPAddress) else { return nil }
            self.record = record
            self.url = url
            self.addresses = addresses
        }

        init?(dictionary: [String: Any]) {
            guard let record = dictionary["remotePassword"] as? String,
                  let url = dictionary["url"] as? String,
                  let addresses = dictionary["addresses"] as? [String] else { return nil }
            self.init(record: record, url: url, addresses: addresses)
        }

        /// `remotePassword` is the key the HTTP server reads its verifier from.
        var dictionary: [String: Any] {
            ["remotePassword": record, "url": url.absoluteString, "addresses": addresses]
        }
    }

    /// Accepts only `https://<dns name>:7443`, the form of this Mac's Tailscale address.
    static func validatedURL(_ raw: String) -> URL? {
        let prefix = "https://"
        let suffix = ":\(TSAccess.remotePort)"
        guard raw.hasPrefix(prefix), raw.hasSuffix(suffix) else { return nil }
        let host = raw.dropFirst(prefix.count).dropLast(suffix.count)
        guard !host.isEmpty, host.utf8.count <= 253, host.contains("."),
              let first = host.first, let last = host.last,
              first.isLetter || first.isNumber, last.isLetter || last.isNumber,
              host.allSatisfy({ $0.isASCII && ($0.isLetter || $0.isNumber || $0 == "-" || $0 == ".") }),
              !host.contains("..") else { return nil }
        guard let url = URL(string: raw), url.absoluteString == raw else { return nil }
        return url
    }

    static func isIPAddress(_ text: String) -> Bool {
        var v4 = in_addr()
        var v6 = in6_addr()
        return text.withCString { inet_pton(AF_INET, $0, &v4) == 1 || inet_pton(AF_INET6, $0, &v6) == 1 }
    }

    static func readState(paths: Paths = .system) -> State? {
        State(dictionary: SettingsStore.readDictionary(from: paths.state))
    }

    // MARK: - Root side (the daemon)

    /// What the login window host prints, including the reason for a crash, which the
    /// access log cannot hold. Next to the access log, root-owned.
    static func hostOutputURL(paths: Paths = .system) -> URL {
        paths.accessLog.deletingLastPathComponent().appendingPathComponent("prelogin-host.log")
    }

    static func agentPlist(executablePath: String, outputPath: String) -> [String: Any] {
        [
            "Label": agentLabel,
            "ProgramArguments": [executablePath, "--prelogin"],
            // Loaded into the login window's session only, never into a user's.
            "LimitLoadToSessionType": ["LoginWindow"],
            "RunAtLoad": true,
            // The host exits with 0 when a user logs in or there is nothing to serve,
            // and is started again only after a failure.
            "KeepAlive": ["SuccessfulExit": false],
            "ThrottleInterval": 10,
            "ProcessType": "Interactive",
            "StandardOutPath": outputPath,
            "StandardErrorPath": outputPath
        ]
    }

    /// Copies the app into the root-only folder, checks the copy, and points the job at
    /// it. The copy is checked rather than the original, so nothing can be swapped in
    /// between the check and the use. An existing copy stays in place if the new one
    /// fails the check.
    /// Whether a copied app is a folder holding its program as an ordinary file, with no
    /// symbolic link standing in for the app, its `Contents`, or the program.
    static func isRealCopy(_ app: URL) -> Bool {
        func kind(_ url: URL) -> mode_t? {
            var info = stat()
            return lstat(url.path, &info) == 0 ? info.st_mode & S_IFMT : nil
        }
        let program = app.appendingPathComponent(executableRelativePath)
        return kind(app) == S_IFDIR
            && kind(app.appendingPathComponent("Contents")) == S_IFDIR
            && kind(program.deletingLastPathComponent()) == S_IFDIR
            && kind(program) == S_IFREG
    }

    static func installAgent(source: Source, paths: Paths = .system) throws {
        let manager = FileManager.default
        guard let bundle = source.bundle,
              manager.fileExists(atPath: bundle.appendingPathComponent(executableRelativePath).path) else {
            throw PreLoginError("The CokacRemote program could not be found.")
        }
        let folder = paths.appCopy.deletingLastPathComponent()
        try manager.createDirectory(at: folder, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        // The folder may be left over from an earlier version: make sure of its mode.
        try manager.setAttributes([.posixPermissions: 0o700], ofItemAtPath: folder.path)
        var folderInfo = stat()
        guard lstat(folder.path, &folderInfo) == 0, (folderInfo.st_mode & S_IFMT) == S_IFDIR,
              folderInfo.st_uid == geteuid(), (folderInfo.st_mode & 0o077) == 0 else {
            throw PreLoginError("The folder for the login window copy is not private.")
        }

        // Clear out what an interrupted earlier attempt may have left behind.
        for leftover in (try? manager.contentsOfDirectory(atPath: folder.path)) ?? [] where leftover.hasPrefix("staging-") {
            try? manager.removeItem(at: folder.appendingPathComponent(leftover))
        }
        let staging = folder.appendingPathComponent("staging-\(UUID().uuidString).app")
        defer { try? manager.removeItem(at: staging) }
        // Copy the app itself, never a link to it. `copyItem` copies a symbolic link as a
        // link, and the signature check below follows links, so a link in place of the
        // app would pass and leave root running a program from wherever it points.
        try manager.copyItem(at: bundle.resolvingSymlinksInPath(), to: staging)
        guard isRealCopy(staging) else {
            throw PreLoginError("The installed CokacRemote is a link rather than the app itself, so it was not set up to run at the login window.")
        }
        guard source.isGenuine(staging) else {
            throw PreLoginError("The installed CokacRemote does not carry this app's signature, so it was not set up to run at the login window.")
        }
        try removeIfPresent(paths.appCopy)
        try manager.moveItem(at: staging, to: paths.appCopy)

        let executablePath = paths.appCopy.appendingPathComponent(executableRelativePath).path
        // launchd opens the output file but does not make its folder.
        let output = hostOutputURL(paths: paths)
        try manager.createDirectory(
            at: output.deletingLastPathComponent(), withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700]
        )
        let data = try PropertyListSerialization.data(
            fromPropertyList: agentPlist(executablePath: executablePath, outputPath: output.path), format: .xml, options: 0
        )
        try manager.createDirectory(
            at: paths.agentPlist.deletingLastPathComponent(), withIntermediateDirectories: true
        )
        try data.write(to: paths.agentPlist, options: .atomic)
        // launchd ignores a job file that others could have written.
        var attributes: [FileAttributeKey: Any] = [.posixPermissions: 0o644]
        if geteuid() == 0 {
            attributes[.ownerAccountID] = 0
            attributes[.groupOwnerAccountID] = 0
        }
        try manager.setAttributes(attributes, ofItemAtPath: paths.agentPlist.path)
    }

    static func removeAgent(paths: Paths = .system) throws {
        try removeIfPresent(paths.agentPlist)
        try removeIfPresent(paths.state)
        try removeIfPresent(paths.appCopy.deletingLastPathComponent())
    }

    private static func removeIfPresent(_ url: URL) throws {
        do {
            try FileManager.default.removeItem(at: url)
        } catch let error as CocoaError where error.code == .fileNoSuchFile {
            return
        }
    }

    /// Brings the root-only copy up to date with the installed app, for when the app has
    /// been updated since the job was set up. Called when the daemon starts.
    static func refreshAgentIfInstalled(source: Source, paths: Paths = .system) {
        guard isEnabled(paths: paths) else { return }
        // Leave a copy that is already current alone: the login window host may be
        // running from it at this very moment.
        if let bundle = source.bundle, let installed = source.identity(bundle),
           installed == source.identity(paths.appCopy), source.isGenuine(paths.appCopy) {
            return
        }
        let log = AccessLog(url: paths.accessLog)
        do {
            try installAgent(source: source, paths: paths)
            log.record("login-window-copy-updated")
        } catch {
            NSLog("CokacRemote daemon: could not update the login window copy: %@", error.localizedDescription)
            log.record("login-window-failed", ["detail": "update copy: \(error.localizedDescription)"])
        }
        log.flush()
    }

    /// Answers one request line read by the daemon, or returns nil when the line is not
    /// a login window request. Everything but `status` is refused unless the caller is an
    /// administrator. Turning the option on starts a root service that the network can
    /// reach, so that also takes an administrator's password, typed for this request:
    /// being logged in as one is not enough, or any program running in that account
    /// could turn it on unseen. Keeping it current and turning it off need no password.
    static func handleDaemonCommand(
        _ request: [String: Any],
        peerIsAdmin: Bool,
        peer: String? = nil,
        source: Source,
        paths: Paths = .system
    ) -> [String: Any]? {
        guard request["action"] as? String == "prelogin" else { return nil }
        // Who turned this on or off, and every refusal, goes to the login window's
        // access log, where `cokacremote log` shows it. `peer` is the caller's user ID.
        // A request can be repeated at will by whoever is logged in, so the same line is
        // counted rather than written again (see `AccessLog.recordRepeating`).
        // Turning the option on takes an administrator's password each time, so that and
        // turning it off are always written.
        func note(_ event: String, _ detail: String? = nil, always: Bool = false) {
            let log = AccessLog.shared(for: paths.accessLog)
            let fields: KeyValuePairs<String, String?> = ["by": peer.map { "uid:" + $0 }, "detail": detail]
            if always { log.record(event, fields) } else { log.recordRepeating(event, fields) }
            log.flush()
        }
        func reply(error: String? = nil) -> [String: Any] {
            var fields: [String: Any] = [
                "ok": error == nil,
                "enabled": isEnabled(paths: paths),
                "ready": readState(paths: paths) != nil
            ]
            if let error { fields["error"] = error }
            return fields
        }
        let operation = request["op"] as? String ?? ""
        if operation == "status" { return reply() }
        guard peerIsAdmin else {
            note("login-window-refused", "\(operation): not an administrator")
            return reply(error: "An administrator account is required.")
        }
        do {
            switch operation {
            case "enable":
                guard source.provesAdministrator(request["authorization"] as? String) else {
                    note("login-window-refused", "enable: no administrator password")
                    return reply(error: "An administrator's password is required to turn this on.")
                }
                try installAgent(source: source, paths: paths)
                note("login-window-on", always: true)
            case "disable":
                let wasOn = isEnabled(paths: paths)
                try removeAgent(paths: paths)
                if wasOn { note("login-window-off", always: true) }
            case "sync":
                guard let state = State(dictionary: request["state"] as? [String: Any] ?? [:]) else {
                    note("login-window-refused", "sync: settings not valid")
                    return reply(error: "The login window settings are not valid.")
                }
                try SettingsStore.writeDictionary(state.dictionary, to: paths.state)
                note("login-window-settings-saved", state.url.host)
            case "clear":
                try removeIfPresent(paths.state)
                note("login-window-settings-cleared")
            case "log":
                let wanted = (request["count"] as? NSNumber)?.intValue ?? 50
                var fields = reply()
                fields["lines"] = AccessLog(url: paths.accessLog).tail(min(max(wanted, 1), 500))
                return fields
            default:
                return reply(error: "Unknown request.")
            }
            return reply()
        } catch {
            note("login-window-failed", "\(operation): \(error.localizedDescription)")
            return reply(error: error.localizedDescription)
        }
    }

    /// Whether the account belongs to the `admin` group, directly or through another group.
    static func isAdministrator(uid: uid_t) -> Bool {
        if uid == 0 { return true }
        guard let entry = getpwuid(uid), let name = entry.pointee.pw_name else { return false }
        let adminGroup: Int32 = 80
        let primary = Int32(bitPattern: entry.pointee.pw_gid)
        if primary == adminGroup { return true }
        var count: Int32 = 64
        var groups = [Int32](repeating: 0, count: Int(count))
        guard getgrouplist(name, primary, &groups, &count) >= 0 else { return false }
        return groups.prefix(Int(max(count, 0))).contains(adminGroup)
    }
}

struct PreLoginError: LocalizedError {
    let errorDescription: String?
    /// The person was asked for a password and chose not to give one.
    let cancelled: Bool
    init(_ message: String, cancelled: Bool = false) {
        errorDescription = message
        self.cancelled = cancelled
    }
}

/// Proof that an administrator typed their password, made by the app and checked by the
/// root daemon. The app asks macOS for the `system.privilege.admin` right, which shows
/// the system's own password dialog, and passes the daemon a reference to that grant;
/// the daemon asks macOS whether the reference really holds the right. The password
/// itself never reaches either program.
enum AdminAuthorization {
    private static let right = "system.privilege.admin"

    private static func withRights<T>(_ body: (UnsafePointer<AuthorizationRights>) -> T) -> T {
        right.withCString { name in
            var item = AuthorizationItem(name: name, valueLength: 0, value: nil, flags: 0)
            return withUnsafeMutablePointer(to: &item) { items in
                var rights = AuthorizationRights(count: 1, items: items)
                return body(&rights)
            }
        }
    }

    /// App side. Asks for the password, runs `body` with the proof, then gives the right
    /// up again so that nothing else can reuse it.
    static func withProof(_ body: (String) throws -> Void) throws {
        var created: AuthorizationRef?
        guard AuthorizationCreate(nil, nil, [], &created) == errAuthorizationSuccess, let authorization = created else {
            throw PreLoginError("macOS could not ask for an administrator's password.")
        }
        defer { _ = AuthorizationFree(authorization, [.destroyRights]) }
        let status = withRights {
            AuthorizationCopyRights(authorization, $0, nil, [.interactionAllowed, .extendRights, .preAuthorize], nil)
        }
        guard status == errAuthorizationSuccess else {
            if status == errAuthorizationCanceled {
                throw PreLoginError("Cancelled.", cancelled: true)
            }
            throw PreLoginError("An administrator's password is required to turn this on (\(status)).")
        }
        var external = AuthorizationExternalForm()
        guard AuthorizationMakeExternalForm(authorization, &external) == errAuthorizationSuccess else {
            throw PreLoginError("macOS could not pass the authorization on.")
        }
        let proof = withUnsafeBytes(of: &external) { Data($0) }.base64EncodedString()
        try body(proof)
    }

    /// Daemon side. True only when the proof refers to a grant that holds the right now.
    /// The daemon cannot show a dialog, so nothing is granted here that was not already.
    static func verify(_ proof: String?) -> Bool {
        guard let proof, let data = Data(base64Encoded: proof),
              data.count == MemoryLayout<AuthorizationExternalForm>.size else { return false }
        var external = AuthorizationExternalForm()
        withUnsafeMutableBytes(of: &external) { $0.copyBytes(from: data) }
        var created: AuthorizationRef?
        guard AuthorizationCreateFromExternalForm(&external, &created) == errAuthorizationSuccess,
              let authorization = created else { return false }
        defer { _ = AuthorizationFree(authorization, []) }
        return withRights {
            AuthorizationCopyRights(authorization, $0, nil, [.extendRights], nil)
        } == errAuthorizationSuccess
    }
}

/// The app's side of the conversation with the root daemon: one request, one reply.
enum PreLoginControl {
    static let daemonUnavailable = "Turn on Remote Unlock first. The login window option is set up by its background service."

    /// Sends one request line to the daemon and waits for its reply line.
    static func request(
        _ fields: [String: Any],
        socketPath: String = PrivilegedDaemonService.socketPath,
        timeout: Int = 5
    ) -> [String: Any]? {
        var message = fields
        message["action"] = "prelogin"
        guard var line = try? JSONSerialization.data(withJSONObject: message) else { return nil }
        line.append(0x0A)

        let sock = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        guard sock >= 0 else { return nil }
        defer { Darwin.close(sock) }
        var nosigpipe: Int32 = 1
        setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe, socklen_t(MemoryLayout<Int32>.size))
        var limit = timeval(tv_sec: timeout, tv_usec: 0)
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &limit, socklen_t(MemoryLayout<timeval>.size))
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &limit, socklen_t(MemoryLayout<timeval>.size))

        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let maxLen = MemoryLayout.size(ofValue: addr.sun_path)
        guard socketPath.utf8.count < maxLen else { return nil }
        _ = withUnsafeMutablePointer(to: &addr.sun_path.0) { ptr in
            socketPath.withCString { strncpy(ptr, $0, maxLen - 1) }
        }
        let connected = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(sock, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        guard connected == 0 else { return nil }

        let sent = line.withUnsafeBytes { Darwin.send(sock, $0.baseAddress, $0.count, 0) }
        guard sent == line.count else { return nil }

        var reply = Data()
        var chunk = [UInt8](repeating: 0, count: 1024)
        while reply.count < 512 * 1024 {
            let n = Darwin.read(sock, &chunk, chunk.count)
            guard n > 0 else { break }
            reply.append(chunk, count: n)
            if chunk.prefix(n).contains(0x0A) { break }
        }
        guard let end = reply.firstIndex(of: 0x0A) else { return nil }
        return (try? JSONSerialization.jsonObject(with: reply.prefix(upTo: end))) as? [String: Any]
    }

    private static func perform(_ fields: [String: Any]) throws -> [String: Any] {
        guard let reply = request(fields) else { throw PreLoginError(daemonUnavailable) }
        guard reply["ok"] as? Bool == true else {
            throw PreLoginError(reply["error"] as? String ?? "The login window option could not be changed.")
        }
        return reply
    }

    /// `enabled`: the login window job is installed. `ready`: it also has a password and
    /// address to serve with. Nil when the daemon cannot be reached.
    static func status() -> (enabled: Bool, ready: Bool)? {
        guard let reply = request(["op": "status"]) else { return nil }
        return (reply["enabled"] as? Bool == true, reply["ready"] as? Bool == true)
    }

    /// Turning it on asks for an administrator's password; turning it off does not.
    static func setEnabled(_ enabled: Bool) throws {
        guard enabled else {
            _ = try perform(["op": "disable"])
            return
        }
        // Find out that the daemon is there before asking anyone for a password.
        guard status() != nil else { throw PreLoginError(daemonUnavailable) }
        try AdminAuthorization.withProof { proof in
            _ = try perform(["op": "enable", "authorization": proof])
        }
    }

    /// The newest entries of the login window host's access log, oldest first. Nil when
    /// the daemon cannot be reached or refuses.
    static func log(_ count: Int) -> [String]? {
        guard let reply = request(["op": "log", "count": count]), reply["ok"] as? Bool == true else { return nil }
        return reply["lines"] as? [String]
    }

    /// Hands the login window host its password verifier and addresses, or takes them
    /// away again when there is nothing valid to hand over (no remote password yet).
    static func sync(_ state: PreLoginAccess.State?) throws {
        if let state {
            _ = try perform(["op": "sync", "state": state.dictionary])
        } else {
            _ = try perform(["op": "clear"])
        }
    }

    /// Whether FileVault is on, which keeps every app from running until the disk has
    /// been unlocked at the Mac itself. Nil when that could not be determined.
    static func fileVaultIsOn() -> Bool? {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/fdesetup")
        process.arguments = ["isactive"]
        let output = Pipe()
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        guard (try? process.run()) != nil else { return nil }
        let data = output.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        switch String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines) {
        case "true": return true
        case "false": return false
        default: return nil
        }
    }
}

/// Keeps the login window host's saved state in step with the user's host: the same
/// remote password, and the address this Mac currently has on the tailnet.
final class PreLoginSync: @unchecked Sendable {
    static let shared = PreLoginSync()

    private let queue = DispatchQueue(label: "com.cokacdir.cokacremote.prelogin-sync", qos: .utility)
    private let settingsURL: URL
    private let isEnabled: () -> Bool
    private let send: (PreLoginAccess.State?) throws -> Void
    // Only touched on `queue`.
    private var url: String?
    private var addresses: [String] = []
    private var hasSent = false
    private var lastSent: PreLoginAccess.State?

    init(
        settingsURL: URL = SettingsStore.defaultURL,
        isEnabled: @escaping () -> Bool = { PreLoginAccess.isEnabled },
        send: @escaping (PreLoginAccess.State?) throws -> Void = { try PreLoginControl.sync($0) }
    ) {
        self.settingsURL = settingsURL
        self.isEnabled = isEnabled
        self.send = send
    }

    /// Called whenever the host has (re)connected to Tailscale.
    func update(url: URL, addresses: [String]) {
        queue.async {
            self.url = url.absoluteString
            self.addresses = addresses
            self.syncOnQueue(force: false)
        }
    }

    /// Called when the remote password may have changed, or the option was just turned on.
    func refresh(force: Bool = false) {
        queue.async { self.syncOnQueue(force: force) }
    }

    /// Waits until every request made so far has been dealt with.
    func waitUntilIdle() {
        queue.sync {}
    }

    private func syncOnQueue(force: Bool) {
        guard isEnabled() else {
            hasSent = false
            lastSent = nil
            return
        }
        // Without a tailnet address there is nothing new to say; keep what was saved.
        guard let url else { return }
        let record = SettingsStore.readDictionary(from: settingsURL)["remotePassword"] as? String ?? ""
        let state = PreLoginAccess.State(record: record, url: url, addresses: addresses)
        if !force, hasSent, state == lastSent { return }
        do {
            try send(state)
            hasSent = true
            lastSent = state
        } catch {
            hasSent = false
            NSLog("CokacRemote login window access: %@", error.localizedDescription)
        }
    }
}
