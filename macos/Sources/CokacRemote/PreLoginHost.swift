import AppKit
import SystemConfiguration

/// The host that serves the login window (`CokacRemote --prelogin`).
///
/// launchd starts it as root in the login window's session whenever that window is
/// shown: after a restart, and after a user logs out. It lets someone who knows the
/// remote password see the login window and type into it, so they can log in. Once a
/// user is logged in it quits, and the ordinary host, started as that user's login item,
/// takes over on the same port. See `PreLoginAccess` for how it is installed and fed.
@MainActor
final class PreLoginHost: NSObject, NSApplicationDelegate {
    /// Exit codes matter here: launchd starts the job again only after a failure, so
    /// "nothing to do" exits with 0 and "could not serve" exits with 1.
    static func run() -> Never {
        guard geteuid() == 0 else {
            fputs("CokacRemote --prelogin is started by launchd at the login window.\n", stderr)
            exit(0)
        }
        guard !userIsLoggedIn() else { exit(0) }
        guard let state = PreLoginAccess.readState() else {
            NSLog("CokacRemote login window host: no saved password and address, nothing to serve")
            let log = AccessLog(url: PreLoginAccess.accessLogURL)
            log.record("prelogin-host-idle", ["detail": "no saved remote password and address"])
            log.flush()
            exit(0)
        }
        let app = NSApplication.shared
        let delegate = PreLoginHost(state: state)
        app.delegate = delegate
        app.setActivationPolicy(.prohibited)
        withExtendedLifetime(delegate) { app.run() }
        exit(0)
    }

    /// Whether a user owns the console. At the login window nobody does.
    nonisolated static func userIsLoggedIn(
        consoleUser: () -> String? = { SCDynamicStoreCopyConsoleUser(nil, nil, nil) as String? }
    ) -> Bool {
        guard let name = consoleUser() else { return false }
        return !name.isEmpty && name != "loginwindow"
    }

    private let state: PreLoginAccess.State
    private let host = HostController(preLogin: true)
    private let accessLog = AccessLog(url: PreLoginAccess.accessLogURL)
    private var server: HostHTTPServer!

    init(state: PreLoginAccess.State) {
        self.state = state
        super.init()
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        host.directConfig.enabled = false
        host.access = TSAccess(url: state.url, addresses: state.addresses, peers: [])
        let accessLog = self.accessLog
        let server = HostHTTPServer(
            webRoot: Bundle.main.resourceURL!.appendingPathComponent("Web"),
            port: TSAccess.localPort,
            handler: { [host] request in
                await host.handle(request)
            },
            createUpload: { _, _, _, _, _, _ in
                throw PlatformError("Not available until someone logs in to this Mac.", status: 403)
            },
            downloadLookup: { _ in nil },
            // The saved state file holds the verifier under the key the server reads.
            passwordSettingsURL: PreLoginAccess.Paths.system.state,
            onRevocation: { [host] in await host.media.closeRevokedViewers() },
            accessLog: accessLog
        )
        self.server = server
        host.media.accessLog = accessLog

        Task {
            do {
                try await server.run()
            } catch {
                // Usually the port is still held by a user's host (fast user switching).
                NSLog("CokacRemote login window host: %@", error.localizedDescription)
                accessLog.record("prelogin-host-failed", ["error": error.localizedDescription])
                accessLog.flush()
                exit(1)
            }
        }
        Task { [state] in
            do {
                try await server.waitUntilListening()
            } catch {
                // The task running the server reports why and ends the process.
                return
            }
            await server.setRemoteURL(state.url)
            let permissions = PlatformPermissions.status()
            accessLog.record("prelogin-host-started", [
                "version": Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String,
                "screen-recording": permissions["screen"] == true ? "yes" : "no",
                "accessibility": permissions["control"] == true ? "yes" : "no"
            ])
        }
        Task { [weak self] in
            var tick = 0
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                guard let self else { return }
                if Self.userIsLoggedIn() {
                    await self.handOver()
                }
                tick &+= 1
                if tick % 2 == 0, self.host.media.sessionCount > 0 {
                    self.host.media.closeRevokedViewers()
                }
            }
        }
    }

    /// A user has logged in: free the port for that user's host and leave.
    private func handOver() async -> Never {
        accessLog.record("prelogin-host-stopped", ["reason": "user logged in"])
        await server.stop()
        accessLog.flush(writingRepeats: true)
        exit(0)
    }
}
