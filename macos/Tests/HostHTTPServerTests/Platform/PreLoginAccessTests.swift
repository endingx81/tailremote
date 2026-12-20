import Darwin
import Foundation
import XCTest
@testable import CokacRemote

final class PreLoginAccessTests: XCTestCase {
    private static let record = RemotePassword.verifier(for: "correct horse battery")!
    private static let url = "https://mac-mini.tail1234.ts.net:7443"
    /// Stands in for the proof that an administrator has just typed their password.
    private static let proof = "password-typed"

    private var root: URL!
    private var paths: PreLoginAccess.Paths!
    private var bundle: URL!
    private var source: PreLoginAccess.Source!

    /// The program the installed job is expected to run: the root-only copy.
    private var copiedExecutable: String {
        paths.appCopy.appendingPathComponent(PreLoginAccess.executableRelativePath).path
    }

    /// Stands in for a signed app: a bundle whose "signature" is a marker file.
    private func writeBundle(build: String, genuine: Bool = true) throws {
        let program = bundle.appendingPathComponent(PreLoginAccess.executableRelativePath)
        try? FileManager.default.removeItem(at: bundle)
        try FileManager.default.createDirectory(at: program.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("#!/bin/sh\n".utf8).write(to: program)
        try Data(build.utf8).write(to: bundle.appendingPathComponent("Contents/build"))
        if genuine { try Data().write(to: bundle.appendingPathComponent("Contents/genuine")) }
    }

    override func setUp() {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("CokacRemote-prelogin-\(UUID().uuidString)")
        try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        paths = PreLoginAccess.Paths(
            agentPlist: root.appendingPathComponent("LaunchAgents/agent.plist"),
            state: root.appendingPathComponent("state/prelogin.json"),
            appCopy: root.appendingPathComponent("state/PreLogin.noindex/CokacRemote.app"),
            accessLog: root.appendingPathComponent("logs/prelogin-access.log")
        )
        bundle = root.appendingPathComponent("Applications/CokacRemote.app")
        try? writeBundle(build: "1")
        source = PreLoginAccess.Source(
            bundle: bundle,
            isGenuine: { FileManager.default.fileExists(atPath: $0.appendingPathComponent("Contents/genuine").path) },
            identity: { try? Data(contentsOf: $0.appendingPathComponent("Contents/build")) },
            provesAdministrator: { $0 == Self.proof }
        )
    }

    override func tearDown() {
        try? FileManager.default.removeItem(at: root)
    }

    private func validState() -> PreLoginAccess.State {
        PreLoginAccess.State(record: Self.record, url: Self.url, addresses: ["100.64.0.7", "fd7a:115c:a1e0::7"])!
    }

    // MARK: - Saved state

    func testStateAcceptsATailnetAddressAndRoundTrips() throws {
        let state = validState()
        XCTAssertEqual(state.url.absoluteString, Self.url)
        let copy = try XCTUnwrap(PreLoginAccess.State(dictionary: state.dictionary))
        XCTAssertEqual(copy, state)
    }

    func testStateRejectsAnythingThatIsNotAVerifierAndATailnetAddress() {
        let addresses = ["100.64.0.7"]
        XCTAssertNil(PreLoginAccess.State(record: "", url: Self.url, addresses: addresses))
        XCTAssertNil(PreLoginAccess.State(record: "plain password", url: Self.url, addresses: addresses))
        XCTAssertNil(PreLoginAccess.State(record: Self.record, url: Self.url, addresses: []))
        XCTAssertNil(PreLoginAccess.State(record: Self.record, url: Self.url, addresses: ["not an address"]))
        XCTAssertNil(PreLoginAccess.State(record: Self.record, url: Self.url, addresses: Array(repeating: "100.64.0.7", count: 9)))
        for bad in [
            "http://mac-mini.tail1234.ts.net:7443",
            "https://mac-mini.tail1234.ts.net",
            "https://mac-mini.tail1234.ts.net:443",
            "https://mac-mini.tail1234.ts.net:7443/",
            "https://mac-mini.tail1234.ts.net:7443/path",
            "https://user@mac-mini.tail1234.ts.net:7443",
            "https://mac mini.ts.net:7443",
            "https://localhost:7443",
            "https://.ts.net:7443",
            "https://a..b:7443",
            "https://:7443"
        ] {
            XCTAssertNil(PreLoginAccess.validatedURL(bad), bad)
            XCTAssertNil(PreLoginAccess.State(record: Self.record, url: bad, addresses: addresses), bad)
        }
    }

    // MARK: - The launchd job

    func testAgentRunsOnlyInTheLoginWindowSessionAndRestartsOnlyAfterFailure() {
        let plist = PreLoginAccess.agentPlist(
            executablePath: "/Applications/CokacRemote.app/Contents/MacOS/CokacRemote",
            outputPath: "/Library/Logs/CokacRemote/prelogin-host.log"
        )
        XCTAssertEqual(plist["StandardErrorPath"] as? String, "/Library/Logs/CokacRemote/prelogin-host.log")
        XCTAssertEqual(plist["StandardOutPath"] as? String, "/Library/Logs/CokacRemote/prelogin-host.log")
        XCTAssertEqual(plist["Label"] as? String, PreLoginAccess.agentLabel)
        XCTAssertEqual(plist["ProgramArguments"] as? [String],
                       ["/Applications/CokacRemote.app/Contents/MacOS/CokacRemote", "--prelogin"])
        XCTAssertEqual(plist["LimitLoadToSessionType"] as? [String], ["LoginWindow"])
        XCTAssertEqual(plist["RunAtLoad"] as? Bool, true)
        XCTAssertEqual(plist["KeepAlive"] as? [String: Bool], ["SuccessfulExit": false])
    }

    // MARK: - Daemon requests

    private func command(_ fields: [String: Any], admin: Bool = true) -> [String: Any]? {
        var request = fields
        request["action"] = "prelogin"
        return PreLoginAccess.handleDaemonCommand(
            request, peerIsAdmin: admin, peer: "501", source: source, paths: paths
        )
    }

    func testOtherDaemonLinesAreLeftAlone() {
        XCTAssertNil(PreLoginAccess.handleDaemonCommand(
            ["action": "release", "session": "s"], peerIsAdmin: true, source: source, paths: paths
        ))
        XCTAssertNil(PreLoginAccess.handleDaemonCommand(
            ["display": 1, "payloadB64": "AA=="], peerIsAdmin: true, source: source, paths: paths
        ))
    }

    func testEnableSyncAndDisable() throws {
        var reply = try XCTUnwrap(command(["op": "status"]))
        XCTAssertEqual(reply["ok"] as? Bool, true)
        XCTAssertEqual(reply["enabled"] as? Bool, false)
        XCTAssertEqual(reply["ready"] as? Bool, false)

        reply = try XCTUnwrap(command(["op": "enable", "authorization": Self.proof]))
        XCTAssertEqual(reply["ok"] as? Bool, true)
        XCTAssertEqual(reply["enabled"] as? Bool, true)
        XCTAssertEqual(reply["ready"] as? Bool, false)
        XCTAssertTrue(PreLoginAccess.isEnabled(paths: paths))
        let installed = try XCTUnwrap(NSDictionary(contentsOf: paths.agentPlist))
        // The job runs the private copy, never the app where the user installed it.
        XCTAssertEqual((installed["ProgramArguments"] as? [String])?.first, copiedExecutable)
        XCTAssertTrue(FileManager.default.fileExists(atPath: copiedExecutable))
        let folderMode = try XCTUnwrap(FileManager.default.attributesOfItem(
            atPath: paths.appCopy.deletingLastPathComponent().path)[.posixPermissions] as? NSNumber)
        XCTAssertEqual(folderMode.intValue, 0o700)
        let mode = try XCTUnwrap(FileManager.default.attributesOfItem(atPath: paths.agentPlist.path)[.posixPermissions] as? NSNumber)
        XCTAssertEqual(mode.intValue, 0o644)

        reply = try XCTUnwrap(command(["op": "sync", "state": validState().dictionary]))
        XCTAssertEqual(reply["ok"] as? Bool, true)
        XCTAssertEqual(reply["ready"] as? Bool, true)
        XCTAssertEqual(PreLoginAccess.readState(paths: paths), validState())
        let stateMode = try XCTUnwrap(FileManager.default.attributesOfItem(atPath: paths.state.path)[.posixPermissions] as? NSNumber)
        XCTAssertEqual(stateMode.intValue, 0o600)

        reply = try XCTUnwrap(command(["op": "clear"]))
        XCTAssertEqual(reply["ok"] as? Bool, true)
        XCTAssertEqual(reply["enabled"] as? Bool, true)
        XCTAssertEqual(reply["ready"] as? Bool, false)

        _ = command(["op": "sync", "state": validState().dictionary])
        reply = try XCTUnwrap(command(["op": "disable"]))
        XCTAssertEqual(reply["ok"] as? Bool, true)
        XCTAssertEqual(reply["enabled"] as? Bool, false)
        XCTAssertEqual(reply["ready"] as? Bool, false)
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.agentPlist.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.state.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.appCopy.deletingLastPathComponent().path))

        // Turning it off twice is not an error.
        XCTAssertEqual(command(["op": "disable"])?["ok"] as? Bool, true)
    }

    func testInvalidStateAndUnknownRequestsAreRefused() throws {
        var bad = validState().dictionary
        bad["url"] = "https://evil.example:7443/steal"
        var reply = try XCTUnwrap(command(["op": "sync", "state": bad]))
        XCTAssertEqual(reply["ok"] as? Bool, false)
        XCTAssertNotNil(reply["error"] as? String)
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.state.path))

        reply = try XCTUnwrap(command(["op": "sync"]))
        XCTAssertEqual(reply["ok"] as? Bool, false)

        reply = try XCTUnwrap(command(["op": "format-disk"]))
        XCTAssertEqual(reply["ok"] as? Bool, false)
    }

    func testOnlyAnAdministratorMayChangeAnything() throws {
        for request in [["op": "enable", "authorization": Self.proof], ["op": "disable"], ["op": "clear"],
                        ["op": "log"], ["op": "sync", "state": validState().dictionary]] as [[String: Any]] {
            let reply = try XCTUnwrap(command(request, admin: false))
            XCTAssertEqual(reply["ok"] as? Bool, false, "\(request["op"] ?? "")")
        }
        XCTAssertFalse(PreLoginAccess.isEnabled(paths: paths))
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.state.path))
        // Asking whether it is on is allowed.
        XCTAssertEqual(command(["op": "status"], admin: false)?["ok"] as? Bool, true)
    }

    func testTurningItOnTakesAnAdministratorsPasswordEvenForAnAdministrator() throws {
        // Logged in as an administrator, but nobody typed a password for this request.
        for request in [["op": "enable"], ["op": "enable", "authorization": "guess"],
                        ["op": "enable", "authorization": ""]] as [[String: Any]] {
            let reply = try XCTUnwrap(command(request))
            XCTAssertEqual(reply["ok"] as? Bool, false)
            XCTAssertEqual(reply["enabled"] as? Bool, false)
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.agentPlist.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.appCopy.path))

        XCTAssertEqual(command(["op": "enable", "authorization": Self.proof])?["ok"] as? Bool, true)
        // Keeping it current and turning it off stay possible without one.
        XCTAssertEqual(command(["op": "sync", "state": validState().dictionary])?["ok"] as? Bool, true)
        XCTAssertEqual(command(["op": "disable"])?["ok"] as? Bool, true)
    }

    /// The events in the login window's access log, without their timestamps.
    private func loggedEvents() -> [String] {
        AccessLog(url: paths.accessLog).tail(100).map { String($0.split(separator: " ", maxSplits: 1).last ?? "") }
    }

    func testTurningItOnAndOffAndEveryRefusalIsLogged() throws {
        _ = command(["op": "status"])
        XCTAssertEqual(loggedEvents(), [], "asking for the status is not worth a line")

        _ = command(["op": "enable"])
        _ = command(["op": "enable", "authorization": Self.proof], admin: false)
        _ = command(["op": "enable", "authorization": Self.proof])
        _ = command(["op": "sync", "state": ["url": "https://evil.example/"]])
        _ = command(["op": "sync", "state": validState().dictionary])
        _ = command(["op": "clear"])
        _ = command(["op": "disable"])
        _ = command(["op": "disable"])
        XCTAssertEqual(loggedEvents(), [
            "login-window-refused by=uid:501 detail=\"enable: no administrator password\"",
            "login-window-refused by=uid:501 detail=\"enable: not an administrator\"",
            "login-window-on by=uid:501",
            "login-window-refused by=uid:501 detail=\"sync: settings not valid\"",
            "login-window-settings-saved by=uid:501 detail=mac-mini.tail1234.ts.net",
            "login-window-settings-cleared by=uid:501",
            "login-window-off by=uid:501"
        ])
        // Neither the password verifier nor anything typed is ever in it.
        XCTAssertFalse(loggedEvents().joined().contains(Self.record))
    }

    func testAnAppThatFailsTheCheckLeavesALine() throws {
        try writeBundle(build: "evil", genuine: false)
        _ = command(["op": "enable", "authorization": Self.proof])
        let events = loggedEvents()
        XCTAssertEqual(events.count, 1)
        XCTAssertTrue(events[0].hasPrefix("login-window-failed by=uid:501 detail=\"enable: "), events[0])
    }

    func testProofThatIsNotAnAuthorizationReferenceIsRejected() {
        XCTAssertFalse(AdminAuthorization.verify(nil))
        XCTAssertFalse(AdminAuthorization.verify(""))
        XCTAssertFalse(AdminAuthorization.verify("not base64 !!"))
        XCTAssertFalse(AdminAuthorization.verify(Data(repeating: 7, count: 8).base64EncodedString()))
        // The right size, but it refers to no grant that macOS knows of.
        XCTAssertFalse(AdminAuthorization.verify(Data(repeating: 7, count: 32).base64EncodedString()))
    }

    func testLoginWindowLogIsReadThroughTheDaemonAndOnlyByAnAdministrator() throws {
        let log = AccessLog(url: paths.accessLog)
        for index in 1...5 { log.record("login-failed", ["peer": "100.64.0.\(index)"]) }
        log.flush()

        let refused = try XCTUnwrap(command(["op": "log"], admin: false))
        XCTAssertEqual(refused["ok"] as? Bool, false)
        XCTAssertNil(refused["lines"])

        // The refusal itself is the newest line.
        let reply = try XCTUnwrap(command(["op": "log", "count": 3]))
        XCTAssertEqual(reply["ok"] as? Bool, true)
        let lines = try XCTUnwrap(reply["lines"] as? [String])
        XCTAssertEqual(lines.count, 3)
        XCTAssertTrue(lines[1].hasSuffix("login-failed peer=100.64.0.5"), lines[1])
        XCTAssertTrue(lines[2].contains("login-window-refused by=uid:501"), lines[2])
    }

    func testLoginWindowEntriesAreShownInOrderWithTheRest() {
        let own = [
            "2026-12-20T09:00:00+09:00 host-started version=1.3.0",
            "2026-12-20T09:05:00+09:00 login-ok peer=100.64.0.9"
        ]
        let loginWindow = [
            "2026-12-20T08:59:00+09:00 login-failed peer=100.64.0.66",
            "2026-12-20T09:01:00+09:00 login-ok peer=100.64.0.9"
        ]
        XCTAssertEqual(CokacRemoteCLI.mergeLogLines(own, loginWindow: loginWindow, count: 50), [
            "2026-12-20T08:59:00+09:00 login-failed peer=100.64.0.66 at=login-window",
            "2026-12-20T09:00:00+09:00 host-started version=1.3.0",
            "2026-12-20T09:01:00+09:00 login-ok peer=100.64.0.9 at=login-window",
            "2026-12-20T09:05:00+09:00 login-ok peer=100.64.0.9"
        ])
        // The newest entries are kept when there are more than were asked for.
        XCTAssertEqual(CokacRemoteCLI.mergeLogLines(own, loginWindow: loginWindow, count: 2).first,
                       "2026-12-20T09:01:00+09:00 login-ok peer=100.64.0.9 at=login-window")
        XCTAssertEqual(CokacRemoteCLI.mergeLogLines(own, loginWindow: [], count: 50), own)
    }

    func testEnableNeedsAProgramToRun() throws {
        let request: [String: Any] = ["action": "prelogin", "op": "enable", "authorization": Self.proof]
        var missing = source!
        missing.bundle = nil
        var reply = try XCTUnwrap(PreLoginAccess.handleDaemonCommand(
            request, peerIsAdmin: true, source: missing, paths: paths
        ))
        XCTAssertEqual(reply["ok"] as? Bool, false)
        missing.bundle = root.appendingPathComponent("Applications/Missing.app")
        reply = try XCTUnwrap(PreLoginAccess.handleDaemonCommand(
            request, peerIsAdmin: true, source: missing, paths: paths
        ))
        XCTAssertEqual(reply["ok"] as? Bool, false)
        XCTAssertFalse(PreLoginAccess.isEnabled(paths: paths))
    }

    func testAnAppThatFailsTheSignatureCheckIsNeverSetUpToRunAsRoot() throws {
        // Someone has swapped the installed app for their own.
        try writeBundle(build: "evil", genuine: false)
        let reply = try XCTUnwrap(command(["op": "enable", "authorization": Self.proof]))
        XCTAssertEqual(reply["ok"] as? Bool, false)
        XCTAssertEqual(reply["enabled"] as? Bool, false)
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.agentPlist.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.appCopy.path))
        // Nothing half-copied is left where a later run could pick it up.
        let leftovers = try FileManager.default.contentsOfDirectory(atPath: paths.appCopy.deletingLastPathComponent().path)
        XCTAssertEqual(leftovers, [])
    }

    func testReplacingTheInstalledAppDoesNotChangeWhatRunsAtTheLoginWindow() throws {
        XCTAssertEqual(command(["op": "enable", "authorization": Self.proof])?["ok"] as? Bool, true)
        let copiedBuild = paths.appCopy.appendingPathComponent("Contents/build")
        XCTAssertEqual(try Data(contentsOf: copiedBuild), Data("1".utf8))

        // The installed app is swapped afterwards: the copy the job runs is untouched,
        // and a refresh refuses the replacement and keeps the good copy.
        try writeBundle(build: "evil", genuine: false)
        XCTAssertEqual(try Data(contentsOf: copiedBuild), Data("1".utf8))
        PreLoginAccess.refreshAgentIfInstalled(source: source, paths: paths)
        XCTAssertEqual(try Data(contentsOf: copiedBuild), Data("1".utf8))
        XCTAssertTrue(PreLoginAccess.isEnabled(paths: paths))
    }

    func testALinkInPlaceOfTheAppIsNeverWhatRunsAtTheLoginWindow() throws {
        func isLink(_ url: URL) -> Bool {
            var info = stat()
            return lstat(url.path, &info) == 0 && (info.st_mode & S_IFMT) == S_IFLNK
        }
        // The installed path is a link to the app: the app is copied, not the link.
        let link = root.appendingPathComponent("Applications/Linked.app")
        try FileManager.default.createSymbolicLink(at: link, withDestinationURL: bundle)
        source.bundle = link
        try PreLoginAccess.installAgent(source: source, paths: paths)
        XCTAssertFalse(isLink(paths.appCopy))
        XCTAssertTrue(PreLoginAccess.isRealCopy(paths.appCopy))
        XCTAssertEqual(try Data(contentsOf: paths.appCopy.appendingPathComponent("Contents/build")), Data("1".utf8))

        // The program inside the app is a link to something else: refused, and the copy
        // already in place stays.
        let program = bundle.appendingPathComponent(PreLoginAccess.executableRelativePath)
        let elsewhere = root.appendingPathComponent("elsewhere")
        try Data("#!/bin/sh\n".utf8).write(to: elsewhere)
        try FileManager.default.removeItem(at: program)
        try FileManager.default.createSymbolicLink(at: program, withDestinationURL: elsewhere)
        try Data("2".utf8).write(to: bundle.appendingPathComponent("Contents/build"))
        XCTAssertThrowsError(try PreLoginAccess.installAgent(source: source, paths: paths))
        XCTAssertEqual(try Data(contentsOf: paths.appCopy.appendingPathComponent("Contents/build")), Data("1".utf8))
        XCTAssertTrue(PreLoginAccess.isRealCopy(paths.appCopy))
    }

    func testTheCopyFollowsAGenuineUpdateAndIsLeftAloneOtherwise() throws {
        XCTAssertEqual(command(["op": "enable", "authorization": Self.proof])?["ok"] as? Bool, true)
        let copiedBuild = paths.appCopy.appendingPathComponent("Contents/build")
        let marker = paths.appCopy.appendingPathComponent("Contents/untouched")
        try Data().write(to: marker)

        // Same build: the copy is not replaced.
        PreLoginAccess.refreshAgentIfInstalled(source: source, paths: paths)
        XCTAssertTrue(FileManager.default.fileExists(atPath: marker.path))

        // A genuine update is copied over.
        try writeBundle(build: "2")
        PreLoginAccess.refreshAgentIfInstalled(source: source, paths: paths)
        XCTAssertEqual(try Data(contentsOf: copiedBuild), Data("2".utf8))
        XCTAssertFalse(FileManager.default.fileExists(atPath: marker.path))

        // Nothing is installed when the option is off.
        try PreLoginAccess.removeAgent(paths: paths)
        PreLoginAccess.refreshAgentIfInstalled(source: source, paths: paths)
        XCTAssertFalse(PreLoginAccess.isEnabled(paths: paths))
        XCTAssertFalse(FileManager.default.fileExists(atPath: paths.appCopy.path))
    }

    func testRootIsAnAdministrator() {
        XCTAssertTrue(PreLoginAccess.isAdministrator(uid: 0))
        // An account that does not exist is not.
        XCTAssertFalse(PreLoginAccess.isAdministrator(uid: 4_000_000_000))
    }

    // MARK: - Over the daemon's socket

    func testRequestAndReplyThroughTheDaemonStream() throws {
        // sun_path is short, so the socket gets a short name directly in the temp folder.
        let socketPath = FileManager.default.temporaryDirectory
            .appendingPathComponent("cr-\(UUID().uuidString.prefix(8)).sock").path
        defer { unlink(socketPath) }
        let listener = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        XCTAssertGreaterThanOrEqual(listener, 0)
        defer { Darwin.close(listener) }
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let maxLen = MemoryLayout.size(ofValue: addr.sun_path)
        try XCTSkipIf(socketPath.utf8.count >= maxLen, "temporary folder path is too long for a socket")
        _ = withUnsafeMutablePointer(to: &addr.sun_path.0) { ptr in
            socketPath.withCString { strncpy(ptr, $0, maxLen - 1) }
        }
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(listener, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        XCTAssertEqual(bound, 0)
        XCTAssertEqual(Darwin.listen(listener, 2), 0)

        let paths = self.paths!
        let source = self.source!
        let served = expectation(description: "daemon stream finished")
        DispatchQueue.global().async {
            let client = Darwin.accept(listener, nil, nil)
            guard client >= 0 else { return }
            PrivilegedInputDaemon.processClientStream(
                fd: client,
                peerUID: 501,
                isAuthorized: { _ in true },
                onRelease: { _ in },
                onDispatch: { _, _, _ in },
                onReleaseAll: {},
                onCommand: { request in
                    PreLoginAccess.handleDaemonCommand(
                        request, peerIsAdmin: true, source: source, paths: paths
                    )
                }
            )
            served.fulfill()
        }

        let reply = try XCTUnwrap(PreLoginControl.request(["op": "enable", "authorization": Self.proof], socketPath: socketPath))
        XCTAssertEqual(reply["ok"] as? Bool, true)
        XCTAssertEqual(reply["enabled"] as? Bool, true)
        XCTAssertTrue(PreLoginAccess.isEnabled(paths: paths))
        wait(for: [served], timeout: 5)

        // Nothing at that path: the caller is told the daemon is unavailable, not kept waiting.
        unlink(socketPath)
        XCTAssertNil(PreLoginControl.request(["op": "status"], socketPath: socketPath, timeout: 1))
    }

    // MARK: - Keeping the saved state current

    func testSyncSendsOnceAndAgainOnlyWhenSomethingChanged() throws {
        let settings = root.appendingPathComponent("settings.json")
        try SettingsStore.update(at: settings) { $0["remotePassword"] = Self.record }
        let lock = NSLock()
        var sent: [PreLoginAccess.State?] = []
        var enabled = true
        let sync = PreLoginSync(
            settingsURL: settings,
            isEnabled: { lock.withLock { enabled } },
            send: { state in lock.withLock { sent.append(state) } }
        )
        let url = try XCTUnwrap(URL(string: Self.url))

        // Nothing to say before the tailnet address is known.
        sync.refresh()
        sync.waitUntilIdle()
        XCTAssertEqual(lock.withLock { sent.count }, 0)

        sync.update(url: url, addresses: ["100.64.0.7"])
        sync.update(url: url, addresses: ["100.64.0.7"])
        sync.refresh()
        sync.waitUntilIdle()
        XCTAssertEqual(lock.withLock { sent.count }, 1)
        XCTAssertEqual(lock.withLock { sent.last! }?.addresses, ["100.64.0.7"])

        // A new password is passed on.
        let changed = try XCTUnwrap(RemotePassword.verifier(for: "another password"))
        try SettingsStore.update(at: settings) { $0["remotePassword"] = changed }
        sync.refresh()
        sync.waitUntilIdle()
        XCTAssertEqual(lock.withLock { sent.count }, 2)
        XCTAssertEqual(lock.withLock { sent.last! }?.record, changed)

        // Removing the password takes the saved state away.
        try SettingsStore.update(at: settings) { $0.removeValue(forKey: "remotePassword") }
        sync.refresh()
        sync.waitUntilIdle()
        XCTAssertEqual(lock.withLock { sent.count }, 3)
        XCTAssertNil(lock.withLock { sent.last! })

        // While the option is off nothing is sent, and turning it on sends again.
        lock.withLock { enabled = false }
        sync.refresh(force: true)
        sync.waitUntilIdle()
        XCTAssertEqual(lock.withLock { sent.count }, 3)
        lock.withLock { enabled = true }
        sync.refresh()
        sync.waitUntilIdle()
        XCTAssertEqual(lock.withLock { sent.count }, 4)
    }

    func testAFailedSyncIsTriedAgain() throws {
        let settings = root.appendingPathComponent("settings.json")
        try SettingsStore.update(at: settings) { $0["remotePassword"] = Self.record }
        let lock = NSLock()
        var attempts = 0
        let sync = PreLoginSync(
            settingsURL: settings,
            isEnabled: { true },
            send: { _ in
                let attempt = lock.withLock { () -> Int in attempts += 1; return attempts }
                if attempt == 1 { throw PreLoginError("daemon unavailable") }
            }
        )
        sync.update(url: try XCTUnwrap(URL(string: Self.url)), addresses: ["100.64.0.7"])
        sync.refresh()
        sync.refresh()
        sync.waitUntilIdle()
        XCTAssertEqual(lock.withLock { attempts }, 2)
    }

    // MARK: - The login window host

    func testOnlyViewingAndInputAreOfferedBeforeLogin() {
        let allowed: [(String, String)] = [
            ("GET", "/api/device"), ("GET", "/api/status"),
            ("GET", "/api/control-state"), ("POST", "/api/control-state"),
            ("POST", "/api/offer"),
            ("POST", "/api/sessions/abc/stream"), ("POST", "/api/sessions/abc/display"),
            ("GET", "/api/sessions/abc/stats"),
            ("DELETE", "/api/sessions/abc")
        ]
        for (method, path) in allowed {
            XCTAssertTrue(HostController.isAllowedBeforeLogin(method: method, path: path), "\(method) \(path)")
        }
        let refused: [(String, String)] = [
            ("GET", "/api/clipboard"), ("POST", "/api/clipboard"),
            ("POST", "/api/files/upload"), ("GET", "/api/files/download"),
            ("POST", "/api/wake"), ("POST", "/api/direct"), ("POST", "/api/password"),
            ("POST", "/api/update/install"), ("POST", "/api/update/check"),
            ("POST", "/api/displays"), ("DELETE", "/api/displays/virtual"),
            ("POST", "/api/displays/1/mode"),
            ("GET", "/api/drop-target"), ("POST", "/api/drop-target"),
            ("POST", "/api/prelogin/sync"), ("GET", "/api/sessions/abc"),
            ("POST", "/api/sessions/abc/audio")
        ]
        for (method, path) in refused {
            XCTAssertFalse(HostController.isAllowedBeforeLogin(method: method, path: path), "\(method) \(path)")
        }
    }

    @MainActor
    func testLoginWindowHostRefusesEverythingElse() async throws {
        let host = HostController(preLogin: true)
        func request(_ method: String, _ path: String, local: Bool = false) -> HostRequest {
            HostRequest(method: method, path: path, body: Data("{}".utf8), local: local, direct: false,
                        directToken: nil, clientIP: "100.64.0.9", hostHeader: "mac-mini.tail1234.ts.net:7443")
        }
        for (method, path) in [("GET", "/api/clipboard"), ("POST", "/api/clipboard"), ("POST", "/api/wake"),
                               ("POST", "/api/displays"), ("POST", "/api/prelogin/sync")] {
            // Not even a local caller gets past it.
            for local in [false, true] {
                let response = await host.handle(request(method, path, local: local))
                XCTAssertEqual(response.status, 403, "\(method) \(path)")
                let body = try XCTUnwrap(JSONSerialization.jsonObject(with: response.body) as? [String: Any])
                XCTAssertEqual(body["code"] as? String, "prelogin")
            }
        }
        let status = await host.handle(request("GET", "/api/status"))
        XCTAssertEqual(status.status, 200)
        let payload = try XCTUnwrap(JSONSerialization.jsonObject(with: status.body) as? [String: Any])
        XCTAssertEqual(payload["preLogin"] as? Bool, true)
    }

    @MainActor
    func testOrdinaryHostDoesNotAnnounceTheLoginWindowAndKeepsSyncLocal() async throws {
        let host = HostController()
        XCTAssertFalse(host.preLogin)
        let remote = HostRequest(method: "POST", path: "/api/prelogin/sync", body: Data(), local: false, direct: false,
                                 directToken: nil, clientIP: "100.64.0.9", hostHeader: nil)
        let response = await host.handle(remote)
        XCTAssertEqual(response.status, 403)
    }

    func testAUserAtTheConsoleEndsTheLoginWindowHost() {
        XCTAssertFalse(PreLoginHost.userIsLoggedIn(consoleUser: { nil }))
        XCTAssertFalse(PreLoginHost.userIsLoggedIn(consoleUser: { "" }))
        XCTAssertFalse(PreLoginHost.userIsLoggedIn(consoleUser: { "loginwindow" }))
        XCTAssertTrue(PreLoginHost.userIsLoggedIn(consoleUser: { "kim" }))
    }
}
