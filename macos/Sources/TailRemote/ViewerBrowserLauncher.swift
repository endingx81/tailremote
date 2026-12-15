import AppKit
import Darwin
import Foundation

@MainActor
final class ViewerBrowserLauncher {
    struct Target: Equatable, Sendable {
        let appURL: URL
        let bundleID: String
    }

    struct RunningAppRef: Equatable, Sendable {
        let pid: pid_t
        let bundleID: String
        let isTerminated: Bool
        let launchDate: Date?
    }

    private struct OwnedAppIdentity: Equatable, Sendable {
        let pid: pid_t
        let launchDate: Date
    }

    struct Environment {
        var applicationSupportURL: () -> URL?
        var resolveTarget: (URL) -> Target?
        var executableURL: (URL) -> URL?
        var runningApps: (String) -> [RunningAppRef]
        var processArguments: (pid_t) -> [String]?
        var localHostName: () -> String
        var focusWindow: ([pid_t], String, String?) -> Bool
        var openNewInstance: (URL, [String]) async -> RunningAppRef?
        var launchHandoff: (URL, [String]) -> Bool
        var activateApp: (pid_t) -> Void
        var openDefaultBrowser: (URL) -> Bool

        @MainActor
        static let live = Environment(
            applicationSupportURL: {
                FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            },
            resolveTarget: { url in
                ViewerBrowserLauncher.resolveTarget(for: url)
            },
            executableURL: { appURL in
                Bundle(url: appURL)?.executableURL
            },
            runningApps: { bundleID in
                let lower = bundleID.lowercased()
                return NSWorkspace.shared.runningApplications.compactMap { app in
                    guard !app.isTerminated,
                          let bid = app.bundleIdentifier,
                          bid.lowercased() == lower else { return nil }
                    return RunningAppRef(
                        pid: app.processIdentifier,
                        bundleID: bid,
                        isTerminated: app.isTerminated,
                        launchDate: app.launchDate
                    )
                }
            },
            processArguments: { pid in
                ViewerBrowserLauncher.readProcessArguments(pid: pid)
            },
            localHostName: {
                ViewerBrowserLauncher.currentHostName()
            },
            focusWindow: { pids, peerName, host in
                ViewerBrowserLauncher.focusExistingViewerWindow(pids: pids, peerName: peerName, host: host)
            },
            openNewInstance: { appURL, arguments in
                let config = NSWorkspace.OpenConfiguration()
                config.createsNewApplicationInstance = true
                config.activates = true
                config.arguments = arguments
                guard let app = try? await NSWorkspace.shared.openApplication(at: appURL, configuration: config),
                      let bid = app.bundleIdentifier else { return nil }
                return RunningAppRef(
                    pid: app.processIdentifier,
                    bundleID: bid,
                    isTerminated: app.isTerminated,
                    launchDate: app.launchDate
                )
            },
            launchHandoff: { executableURL, arguments in
                let proc = Process()
                proc.executableURL = executableURL
                proc.arguments = arguments
                proc.standardOutput = FileHandle.nullDevice
                proc.standardError = FileHandle.nullDevice
                return (try? proc.run()) != nil
            },
            activateApp: { pid in
                NSRunningApplication(processIdentifier: pid)?.activate(options: [.activateIgnoringOtherApps])
            },
            openDefaultBrowser: { url in
                NSWorkspace.shared.open(url)
            }
        )
    }

    enum ProfileError: Error, Equatable {
        case unrecognizedBundleID
        case missingBaseDirectory
        case invalidDirectory(String)
        case insecureAncestorPermissions(String)
        case permissionUpdateFailed(String)
    }

    nonisolated static let chromiumAppModeBundleIDs: [String] = [
        "com.google.Chrome",
        "com.google.Chrome.beta",
        "com.google.Chrome.dev",
        "com.google.Chrome.canary",
        "com.microsoft.edgemac",
        "com.microsoft.edgemac.Beta",
        "com.microsoft.edgemac.Dev",
        "com.microsoft.edgemac.Canary",
        "com.brave.Browser",
        "com.brave.Browser.beta",
        "com.brave.Browser.nightly",
        "org.chromium.Chromium",
        "net.imput.helium",
        "com.vivaldi.Vivaldi",
        "com.vivaldi.Vivaldi.snapshot"
    ]

    private let env: Environment
    private var ownedByKey: [String: OwnedAppIdentity] = [:]
    private var inFlightByKey: [String: (token: UUID, task: Task<Void, Never>)] = [:]

    init(environment: Environment? = nil) {
        self.env = environment ?? .live
    }

    nonisolated static func isRecognizedChromiumAppModeBundleID(_ bundleID: String) -> Bool {
        let lower = bundleID.lowercased()
        return chromiumAppModeBundleIDs.contains { $0.lowercased() == lower }
    }

    nonisolated static func canonicalProfileKey(for bundleID: String) -> String? {
        let lower = bundleID.lowercased()
        guard isRecognizedChromiumAppModeBundleID(lower),
              !lower.isEmpty, lower != ".", lower != ".." else { return nil }
        for scalar in lower.unicodeScalars {
            let valid = (scalar >= "a" && scalar <= "z")
                || (scalar >= "0" && scalar <= "9")
                || scalar == "." || scalar == "_" || scalar == "-"
            if !valid { return nil }
        }
        return lower
    }

    nonisolated static func resolveTarget(
        for url: URL,
        appURLForBundleID: (String) -> URL? = { NSWorkspace.shared.urlForApplication(withBundleIdentifier: $0) },
        defaultAppURL: (URL) -> URL? = { NSWorkspace.shared.urlForApplication(toOpen: $0) },
        bundleIDForAppURL: (URL) -> String? = { Bundle(url: $0)?.bundleIdentifier }
    ) -> Target? {
        if let appURL = defaultAppURL(url),
           let bundleID = bundleIDForAppURL(appURL),
           isRecognizedChromiumAppModeBundleID(bundleID) {
            return Target(appURL: appURL, bundleID: bundleID)
        }
        for candidateID in chromiumAppModeBundleIDs {
            if let appURL = appURLForBundleID(candidateID),
               let resolvedID = bundleIDForAppURL(appURL),
               isRecognizedChromiumAppModeBundleID(resolvedID) {
                return Target(appURL: appURL, bundleID: resolvedID)
            }
        }
        return nil
    }

    nonisolated static func prepareProfileDirectory(for bundleID: String, baseDirectory: URL?) throws -> URL {
        guard let key = canonicalProfileKey(for: bundleID) else {
            throw ProfileError.unrecognizedBundleID
        }
        guard let baseDirectory else {
            throw ProfileError.missingBaseDirectory
        }
        let resolvedBase = baseDirectory.standardizedFileURL.resolvingSymlinksInPath()
        let baseFD = Darwin.open(resolvedBase.path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW)
        guard baseFD >= 0 else {
            throw ProfileError.invalidDirectory(resolvedBase.path)
        }
        var currentFD = baseFD
        defer { Darwin.close(currentFD) }

        var baseStat = stat()
        guard fstat(currentFD, &baseStat) == 0,
              (baseStat.st_mode & S_IFMT) == S_IFDIR,
              baseStat.st_uid == geteuid() else {
            throw ProfileError.invalidDirectory(resolvedBase.path)
        }
        guard (baseStat.st_mode & 0o022) == 0 else {
            throw ProfileError.insecureAncestorPermissions(resolvedBase.path)
        }

        var currentURL = resolvedBase
        for component in ["TailRemote", "ViewerProfiles", key] {
            currentURL = currentURL.appendingPathComponent(component, isDirectory: true)
            let nextFD = try openOrCreatePrivateChildDirectory(
                parentFD: currentFD,
                name: component,
                displayPath: currentURL.path
            )
            Darwin.close(currentFD)
            currentFD = nextFD
        }

        return currentURL
    }

    private nonisolated static func openOrCreatePrivateChildDirectory(
        parentFD: Int32,
        name: String,
        displayPath: String
    ) throws -> Int32 {
        if mkdirat(parentFD, name, 0o700) != 0 && errno != EEXIST {
            throw ProfileError.invalidDirectory(displayPath)
        }
        let childFD = openat(parentFD, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW)
        guard childFD >= 0 else {
            throw ProfileError.invalidDirectory(displayPath)
        }
        var st = stat()
        guard fstat(childFD, &st) == 0,
              (st.st_mode & S_IFMT) == S_IFDIR,
              st.st_uid == geteuid() else {
            Darwin.close(childFD)
            throw ProfileError.invalidDirectory(displayPath)
        }
        if (st.st_mode & 0o777) != 0o700 && fchmod(childFD, 0o700) != 0 {
            Darwin.close(childFD)
            throw ProfileError.permissionUpdateFailed(displayPath)
        }
        return childFD
    }

    nonisolated static func launchArguments(for url: URL, profileDirectory: URL) -> [String] {
        [
            "--user-data-dir=\(profileDirectory.path)",
            "--disable-extensions",
            "--no-first-run",
            "--no-default-browser-check",
            "--use-mock-keychain",
            "--app=\(url.absoluteString)"
        ]
    }

    nonisolated static func parseProcArgs2(_ data: Data) -> [String]? {
        let int32Size = MemoryLayout<Int32>.size
        guard data.count >= int32Size else { return nil }
        let argc = data.withUnsafeBytes { $0.loadUnaligned(as: Int32.self) }
        guard argc > 0 && argc < 4096 else { return nil }

        var idx = int32Size
        let count = data.count
        while idx < count && data[idx] != 0 { idx += 1 }
        while idx < count && data[idx] == 0 { idx += 1 }

        var args: [String] = []
        args.reserveCapacity(Int(argc))
        while args.count < Int(argc) && idx < count {
            let start = idx
            while idx < count && data[idx] != 0 { idx += 1 }
            let slice = data[start..<idx]
            args.append(String(decoding: slice, as: UTF8.self))
            idx += 1
        }
        return args.isEmpty ? nil : args
    }

    nonisolated static func readProcessArguments(pid: pid_t) -> [String]? {
        guard pid > 0 else { return nil }
        var mib: [Int32] = [CTL_KERN, KERN_PROCARGS2, pid]
        var size = 0
        guard sysctl(&mib, 3, nil, &size, nil, 0) == 0,
              size > MemoryLayout<Int32>.size,
              size <= 1_048_576 else { return nil }

        for _ in 0..<2 {
            var buffer = Data(count: size)
            var actualSize = size
            let result = buffer.withUnsafeMutableBytes { ptr in
                sysctl(&mib, 3, ptr.baseAddress, &actualSize, nil, 0)
            }
            if result == 0 {
                return parseProcArgs2(buffer.prefix(actualSize))
            }
            if errno != ENOMEM { return nil }
            size = min(max(actualSize, size * 2), 1_048_576)
        }
        return nil
    }

    nonisolated static func extractUserDataDir(from arguments: [String]) -> String? {
        var found: String?
        var idx = 1
        while idx < arguments.count {
            let arg = arguments[idx]
            if arg.hasPrefix("--user-data-dir=") {
                found = String(arg.dropFirst("--user-data-dir=".count))
            } else if arg == "--user-data-dir", idx + 1 < arguments.count {
                found = arguments[idx + 1]
                idx += 1
            }
            idx += 1
        }
        return found
    }

    nonisolated static func currentHostName() -> String {
        var buf = [CChar](repeating: 0, count: 256)
        guard gethostname(&buf, buf.count) == 0 else { return "" }
        buf[buf.count - 1] = 0
        return String(cString: buf)
    }

    nonisolated static func parseSingletonLock(target: String) -> (host: String, pid: pid_t)? {
        guard let dash = target.lastIndex(of: "-") else { return nil }
        let host = String(target[..<dash])
        let pidStr = target[target.index(after: dash)...]
        guard !host.isEmpty, let pid = Int32(pidStr), pid > 0 else { return nil }
        return (host, pid)
    }

    private nonisolated static func readValidatedSingletonLock(
        profileDirectory: URL,
        expectedHost: String
    ) -> (pid: pid_t, createdAt: Date)? {
        guard !expectedHost.isEmpty else { return nil }
        let lockPath = profileDirectory.appendingPathComponent("SingletonLock").path
        var lockStat = stat()
        guard lstat(lockPath, &lockStat) == 0,
              (lockStat.st_mode & S_IFMT) == S_IFLNK,
              lockStat.st_uid == geteuid(),
              let dest = try? FileManager.default.destinationOfSymbolicLink(atPath: lockPath),
              let parsed = parseSingletonLock(target: dest),
              parsed.host.caseInsensitiveCompare(expectedHost) == .orderedSame else { return nil }

        let socketPath = profileDirectory.appendingPathComponent("SingletonSocket").path
        var sockStat = stat()
        guard lstat(socketPath, &sockStat) == 0,
              sockStat.st_uid == geteuid(),
              ((sockStat.st_mode & S_IFMT) == S_IFSOCK || (sockStat.st_mode & S_IFMT) == S_IFLNK) else {
            return nil
        }

        let mtime = Date(
            timeIntervalSince1970: TimeInterval(lockStat.st_mtimespec.tv_sec)
                + TimeInterval(lockStat.st_mtimespec.tv_nsec) / 1_000_000_000
        )
        return (parsed.pid, mtime)
    }

    private nonisolated static func normalizedPath(_ path: String) -> String {
        URL(fileURLWithPath: path).standardizedFileURL.resolvingSymlinksInPath().path
    }

    private func findOwnedRunningApplications(
        bundleID: String,
        canonicalKey: String,
        profileDirectory: URL
    ) -> [RunningAppRef] {
        let candidates = env.runningApps(bundleID).filter { !$0.isTerminated }
        guard !candidates.isEmpty else {
            ownedByKey.removeValue(forKey: canonicalKey)
            return []
        }
        let targetPath = Self.normalizedPath(profileDirectory.path)
        var confirmed: [RunningAppRef] = []
        var unreadable: [RunningAppRef] = []

        for app in candidates {
            if let args = env.processArguments(app.pid) {
                if let dir = Self.extractUserDataDir(from: args),
                   Self.normalizedPath(dir) == targetPath {
                    confirmed.append(app)
                }
            } else {
                unreadable.append(app)
            }
        }

        if !confirmed.isEmpty {
            if let launchDate = confirmed[0].launchDate {
                ownedByKey[canonicalKey] = OwnedAppIdentity(pid: confirmed[0].pid, launchDate: launchDate)
            }
            return confirmed
        }
        if let tracked = ownedByKey[canonicalKey],
           let match = unreadable.first(where: { $0.pid == tracked.pid && $0.launchDate == tracked.launchDate }) {
            return [match]
        }
        if let lock = Self.readValidatedSingletonLock(
            profileDirectory: profileDirectory,
            expectedHost: env.localHostName()
        ),
           let match = unreadable.first(where: { app in
               guard app.pid == lock.pid, let launchDate = app.launchDate else { return false }
               // Lock is created after the owning browser launches; reject any lock predating launchDate.
               let delta = lock.createdAt.timeIntervalSince(launchDate)
               return delta >= 0.0 && delta <= 60.0
           }) {
            if let launchDate = match.launchDate {
                ownedByKey[canonicalKey] = OwnedAppIdentity(pid: match.pid, launchDate: launchDate)
            }
            return [match]
        }

        ownedByKey.removeValue(forKey: canonicalKey)
        return []
    }

    func open(_ url: URL, peerName: String) async -> (opened: Bool, focusedExisting: Bool) {
        if let target = env.resolveTarget(url),
           let key = Self.canonicalProfileKey(for: target.bundleID) {
            let previous = inFlightByKey[key]?.task
            let token = UUID()
            var result: (opened: Bool, focusedExisting: Bool) = (false, false)
            let task = Task { @MainActor in
                await previous?.value
                result = await self.openIsolatedChromium(url: url, peerName: peerName, target: target, canonicalKey: key)
                if self.inFlightByKey[key]?.token == token {
                    self.inFlightByKey.removeValue(forKey: key)
                }
            }
            inFlightByKey[key] = (token, task)
            await task.value
            return result
        }

        let safariPIDs = env.runningApps("com.apple.Safari").filter { !$0.isTerminated }.map(\.pid)
        if !safariPIDs.isEmpty && env.focusWindow(safariPIDs, peerName, url.host) {
            return (true, true)
        }
        return (env.openDefaultBrowser(url), false)
    }

    private func openIsolatedChromium(
        url: URL,
        peerName: String,
        target: Target,
        canonicalKey: String
    ) async -> (opened: Bool, focusedExisting: Bool) {
        let profileDir: URL
        do {
            profileDir = try Self.prepareProfileDirectory(
                for: target.bundleID,
                baseDirectory: env.applicationSupportURL()
            )
        } catch {
            NSLog("ViewerBrowserLauncher: failed to prepare profile directory for %@: %@", target.bundleID, "\(error)")
            return (env.openDefaultBrowser(url), false)
        }

        let ownedApps = findOwnedRunningApplications(
            bundleID: target.bundleID,
            canonicalKey: canonicalKey,
            profileDirectory: profileDir
        )
        if !ownedApps.isEmpty && env.focusWindow(ownedApps.map(\.pid), peerName, url.host) {
            return (true, true)
        }

        let args = Self.launchArguments(for: url, profileDirectory: profileDir)
        if let owned = ownedApps.first {
            if let executable = env.executableURL(target.appURL), env.launchHandoff(executable, args) {
                env.activateApp(owned.pid)
                return (true, false)
            }
            return (env.openDefaultBrowser(url), false)
        }

        let preExistingPIDs = Set(env.runningApps(target.bundleID).map(\.pid))
        if let launched = await env.openNewInstance(target.appURL, args) {
            if !preExistingPIDs.contains(launched.pid), let launchDate = launched.launchDate {
                ownedByKey[canonicalKey] = OwnedAppIdentity(pid: launched.pid, launchDate: launchDate)
            }
            return (true, false)
        }
        return (env.openDefaultBrowser(url), false)
    }

    // MARK: - Accessibility Window Reuse

    private nonisolated static let windowMenuTitles = [
        "Window", "窗口", "視窗", "ウィンドウ", "윈도우",
        "Fenster", "Fenêtre", "Ventana", "Finestra", "Janela",
        "Окно", "Okno", "Venster", "Fönster", "Vindue", "Ikkuna", "Pencere"
    ]

    private nonisolated static func axString(_ el: AXUIElement, _ attr: String) -> String? {
        var ref: CFTypeRef?
        guard AXUIElementCopyAttributeValue(el, attr as CFString, &ref) == .success else { return nil }
        return ref as? String
    }

    private nonisolated static func axElements(_ el: AXUIElement, _ attr: String) -> [AXUIElement]? {
        var ref: CFTypeRef?
        guard AXUIElementCopyAttributeValue(el, attr as CFString, &ref) == .success else { return nil }
        return ref as? [AXUIElement]
    }

    private nonisolated static func matchesViewerTitle(_ title: String, prefixes: [String]) -> Bool {
        let lower = title.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard lower.contains("tailremote") else { return false }
        return prefixes.contains { lower.hasPrefix($0) }
    }

    private static func focusViewerWindowViaWindowMenu(
        axApp: AXUIElement,
        app: NSRunningApplication,
        prefixes: [String]
    ) -> Bool {
        var menuBarRef: CFTypeRef?
        guard AXUIElementCopyAttributeValue(axApp, kAXMenuBarAttribute as CFString, &menuBarRef) == .success,
              let menuBarRef,
              let barItems = axElements(menuBarRef as! AXUIElement, kAXChildrenAttribute),
              !barItems.isEmpty else { return false }

        let windowBarItem = barItems.first { item in
            axString(item, kAXTitleAttribute).map { windowMenuTitles.contains($0) } ?? false
        } ?? (barItems.count >= 2 ? barItems[barItems.count - 2] : nil)
        guard let windowBarItem,
              let windowMenu = axElements(windowBarItem, kAXChildrenAttribute)?.first,
              let menuItems = axElements(windowMenu, kAXChildrenAttribute) else { return false }

        for item in menuItems {
            guard let title = axString(item, kAXTitleAttribute),
                  matchesViewerTitle(title, prefixes: prefixes) else { continue }
            if let children = axElements(item, kAXChildrenAttribute), !children.isEmpty { continue }
            if AXUIElementPerformAction(item, kAXPressAction as CFString) == .success {
                app.activate(options: [.activateIgnoringOtherApps])
                return true
            }
        }
        return false
    }

    private static func focusExistingViewerWindow(pids: [pid_t], peerName: String, host: String?) -> Bool {
        guard AXIsProcessTrusted(), !pids.isEmpty else { return false }
        let prefixes = [peerName, host]
            .compactMap { $0?.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .map { $0.lowercased() + " \u{00B7}" }
        guard !prefixes.isEmpty else { return false }

        for pid in pids {
            guard let app = NSRunningApplication(processIdentifier: pid), !app.isTerminated else { continue }
            let axApp = AXUIElementCreateApplication(pid)
            if let windows = axElements(axApp, kAXWindowsAttribute) {
                for window in windows {
                    guard let title = axString(window, kAXTitleAttribute),
                          matchesViewerTitle(title, prefixes: prefixes) else { continue }
                    var minRef: CFTypeRef?
                    if AXUIElementCopyAttributeValue(window, kAXMinimizedAttribute as CFString, &minRef) == .success,
                       (minRef as? Bool) == true {
                        _ = AXUIElementSetAttributeValue(window, kAXMinimizedAttribute as CFString, kCFBooleanFalse)
                    }
                    _ = AXUIElementPerformAction(window, kAXRaiseAction as CFString)
                    app.activate(options: [.activateIgnoringOtherApps])
                    return true
                }
            }
            if focusViewerWindowViaWindowMenu(axApp: axApp, app: app, prefixes: prefixes) {
                return true
            }
        }
        return false
    }
}
