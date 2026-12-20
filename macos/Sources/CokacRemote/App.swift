import AppKit
import Carbon
import Network
import ServiceManagement

@main
@MainActor
enum CokacRemoteApp {
    static func main() {
        if CommandLine.arguments.contains("--daemon") {
            PrivilegedInputDaemon.run()
        }
        if CommandLine.arguments.contains("--prelogin") {
            PreLoginHost.run()
        }
        if CokacRemoteCLI.shouldHandle(CommandLine.arguments) {
            CokacRemoteCLI.run(CommandLine.arguments)
        }
        if CommandLine.arguments.count == 1 {
            CokacRemoteCLI.activateExistingIfRunning()
        }
        let app = NSApplication.shared
        let delegate = AppDelegate()
        app.delegate = delegate
        app.setActivationPolicy(.accessory)
        withExtendedLifetime(delegate) { app.run() }
    }
}

@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let host = HostController()
    private let updater: AppUpdater
    var statusItem: NSStatusItem!

    init(updater: AppUpdater? = nil) {
        self.updater = updater ?? .shared
        super.init()
    }
    private var server: HostHTTPServer!
    private var startupError: String?
    private var peers: [DesktopPeer] = []
    private var discoveryMessage: String = AppLanguage.t("menu.looking")
    private var menuDiscoveryGen: UInt64 = 0
    private weak var openMenu: NSMenu?
    var mainWindow: MainWindowController?
    private var recent: [String: String] {
        get { UserDefaults.standard.dictionary(forKey: "RecentDesktopNames") as? [String: String] ?? [:] }
        set { UserDefaults.standard.set(newValue, forKey: "RecentDesktopNames") }
    }

    static func makeMainMenu(target: AnyObject? = nil) -> NSMenu {
        let mainMenu = NSMenu()
        let appMenuItem = NSMenuItem()
        mainMenu.addItem(appMenuItem)
        let appMenu = NSMenu()
        let quitItem = NSMenuItem(
            title: AppLanguage.t("menu.quit"),
            action: #selector(NSApplication.terminate(_:)),
            keyEquivalent: "q"
        )
        quitItem.keyEquivalentModifierMask = .command
        quitItem.target = target ?? NSApplication.shared
        appMenu.addItem(quitItem)
        appMenuItem.submenu = appMenu
        return mainMenu
    }

    static func installMainMenu(on app: NSApplication, target: AnyObject? = nil) {
        app.mainMenu = makeMainMenu(target: target ?? app)
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        Self.installMainMenu(on: NSApp)
        #if !COKACREMOTE_RELEASE_APP || COKACREMOTE_UI_TEST
        let uiTestMode = UITestHarness.isEnabled(CommandLine.arguments)
        let localKeyURL: URL? = uiTestMode ? nil : LocalKeyStore.defaultURL
        // UI test runs must not write to the real access log.
        let accessLog: AccessLog? = uiTestMode ? nil : AccessLog.shared
        #else
        let uiTestMode = false
        let localKeyURL: URL? = LocalKeyStore.defaultURL
        let accessLog: AccessLog? = AccessLog.shared
        #endif
        let headlessLaunch = CommandLine.arguments.contains("--headless")
        let loginLaunch = headlessLaunch || NSAppleEventManager.shared().currentAppleEvent?
            .paramDescriptor(forKeyword: AEKeyword(keyAEPropData))?.enumCodeValue == AEKeyword(keyAELaunchedAsLogInItem)
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        statusItem.button?.image = Self.makeStatusBarIcon()
        statusItem.button?.toolTip = "CokacRemote"
        let menu = NSMenu()
        menu.delegate = self
        statusItem.menu = menu

        let defaults = UserDefaults.standard
        if !uiTestMode && !defaults.bool(forKey: "ConfiguredLoginItem") {
            let loginItem = SMAppService.mainApp
            do {
                if loginItem.status != .enabled && loginItem.status != .requiresApproval {
                    try loginItem.register()
                }
                defaults.set(true, forKey: "ConfiguredLoginItem")
            } catch {
                NSLog("CokacRemote login item: %@", error.localizedDescription)
            }
        }

        let resources = Bundle.main.resourceURL!.appendingPathComponent("Web")
        host.directConfig.enabled = false
        let transfer = host.transfer
        server = HostHTTPServer(
            webRoot: resources,
            port: uiTestMode ? 0 : TSAccess.localPort,
            handler: { [host] request in
                await host.handle(request)
            },
            createUpload: { filename, destination, relativePath, transferId, isDirectory, destinationPath in
                try await HTTPFileIO.run {
                    try transfer.createUploadFileWithLease(
                        filename: filename,
                        destination: destination,
                        relativePath: relativePath,
                        transferId: transferId,
                        isDirectory: isDirectory,
                        destinationPath: destinationPath
                    )
                }
            },
            downloadLookup: { [host] token in
                await MainActor.run {
                    guard let entry = host.transfer.download(for: token) else { return nil }
                    return (entry.url, entry.name)
                }
            },
            localKeyURL: localKeyURL,
            passwordSettingsURL: SettingsStore.defaultURL,
            onRevocation: { [host] in
                await host.media.closeRevokedViewers()
                // A changed password has to reach the login window host as well.
                if !uiTestMode { PreLoginSync.shared.refresh() }
            },
            accessLog: accessLog
        )
        host.media.accessLog = accessLog
        accessLog?.record("host-started", [
            "version": Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String
        ])
        Task { [weak host, weak self] in
            while let host, !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 2_000_000_000)
                if host.media.sessionCount > 0 { host.media.closeRevokedViewers() }
                // Also picks up a password set from the CLI while the hub is open.
                if let self, let server = self.server { self.hubModel?.passwordSet = server.hasPassword }
            }
        }
        host.onDirectConfigChanged = { [server] config, done in
            guard let server else { done(nil); return }
            Task {
                do {
                    try await server.configureDirect(config)
                    await MainActor.run { done(nil) }
                } catch {
                    await MainActor.run { done(error) }
                }
            }
        }
        Task {
            do { try await server.run() }
            catch {
                startupError = error.localizedDescription
                NSLog("CokacRemote HTTP: %@", error.localizedDescription)
            }
        }
        if !loginLaunch { showMainWindow(refreshPeers: false) }
        #if !COKACREMOTE_RELEASE_APP || COKACREMOTE_UI_TEST
        if uiTestMode {
            Task { @MainActor [weak self] in
                guard let self else { return }
                do { try await self.server.waitUntilListening() }
                catch {
                    fputs("[ui-test] server failed\n", stderr)
                    exit(1)
                }
                RunLoop.main.perform(inModes: [.default]) {
                    MainActor.assumeIsolated {
                        UITestHarness.run(delegate: self, args: CommandLine.arguments)
                    }
                }
            }
            return
        }
        #endif
        Task { [weak self] in
            guard let self else { return }
            do {
                try await self.server.waitUntilListening()
                if self.host.directConfig.enabled {
                    self.host.updateDirect(enabled: true) { [weak self] result in
                        if case .failure(let error) = result {
                            NSLog("CokacRemote Direct Network: %@", error.localizedDescription)
                        } else {
                            self?.mainWindow?.model.refreshLocal()
                        }
                    }
                }
                Task { [weak self] in
                    guard let self else { return }
                    do { try await self.host.displays.restoreVirtual() }
                    catch { self.host.displayError = error.localizedDescription }
                    self.mainWindow?.model.refreshLocal()
                }
                self.updater.startAutomaticChecks()
                self.startTailnetObservers()
                await self.connectTailnet()
            } catch {
                self.startupError = error.localizedDescription
            }
        }
    }

    private var logTailnetErrors = false
    private lazy var tailnetRecovery = TailnetRecoveryController(
        sync: { [weak self] in
            guard let self else { return true }
            return await self.executeTailnetSync(logErrors: self.logTailnetErrors)
        }
    )
    private var wakeObserver: NSObjectProtocol?
    private var pathMonitor: NWPathMonitor?
    private let pathMonitorQueue = DispatchQueue(label: "com.cokacdir.cokacremote.path-monitor", qos: .utility)
    private var lastNetworkPathStatus: NWPath.Status?

    private func startTailnetObservers() {
        if wakeObserver == nil {
            wakeObserver = NSWorkspace.shared.notificationCenter.addObserver(
                forName: NSWorkspace.didWakeNotification,
                object: nil,
                queue: .main
            ) { [weak self] _ in
                MainActor.assumeIsolated {
                    self?.tailnetRecovery.handleWake()
                }
            }
        }
        if pathMonitor == nil {
            let monitor = NWPathMonitor()
            monitor.pathUpdateHandler = { [weak self] path in
                let status = path.status
                DispatchQueue.main.async {
                    guard let self else { return }
                    let hadInitialSnapshot = self.lastNetworkPathStatus != nil
                    self.lastNetworkPathStatus = status
                    if hadInitialSnapshot && status == .satisfied {
                        self.tailnetRecovery.handleNetworkSatisfied(isConnected: self.isTailnetOnline)
                    }
                }
            }
            monitor.start(queue: pathMonitorQueue)
            pathMonitor = monitor
        }
    }

    func applicationWillTerminate(_ notification: Notification) {
        #if !COKACREMOTE_RELEASE_APP || COKACREMOTE_UI_TEST
        let uiTestMode = UITestHarness.isEnabled(CommandLine.arguments)
        #else
        let uiTestMode = false
        #endif
        if !uiTestMode, let server {
            LocalKeyStore.remove(at: LocalKeyStore.defaultURL, matching: server.localKey)
            // Repeated sign-in attempts still being counted would otherwise go unwritten.
            AccessLog.shared.flush(writingRepeats: true)
        }
        tailnetRecovery.stop()
        menuDiscoveryGen &+= 1
        pathMonitor?.cancel()
        pathMonitor = nil
        if let wakeObserver {
            NSWorkspace.shared.notificationCenter.removeObserver(wakeObserver)
            self.wakeObserver = nil
        }
    }

    private func connectTailnet() async {
        await syncTailnetStatus(logErrors: true)
        mainWindow?.model.refreshPeers(skipSync: true)
    }

    private func syncTailnetStatus(logErrors: Bool = false) async {
        #if !COKACREMOTE_RELEASE_APP || COKACREMOTE_UI_TEST
        if UITestHarness.isEnabled(CommandLine.arguments) { return }
        #endif
        if logErrors { logTailnetErrors = true }
        await tailnetRecovery.performSync()
    }

    private var isTailnetOnline: Bool { host.access?.online == true }

    private func executeTailnetSync(logErrors: Bool) async -> Bool {
        let wasConnected = isTailnetOnline
        do {
            let access = try await TSAccess.connectWithGrace(wasConnected: wasConnected)
            guard !Task.isCancelled else { return isTailnetOnline }
            await server.setRemoteURL(access.url)
            host.access = access
            PreLoginSync.shared.update(url: access.url, addresses: access.addresses)
            host.networkError = access.online ? nil : TSAccess.AccessError.reconnecting.errorDescription
        } catch is CancellationError {
            return isTailnetOnline
        } catch {
            guard !Task.isCancelled else { return isTailnetOnline }
            if TSAccess.preservesRemoteOriginOnError(error) {
                await server.markRemoteUnavailable()
            } else {
                await server.setRemoteURL(nil)
            }
            host.access = nil
            host.networkError = error.localizedDescription
            if logErrors {
                NSLog("CokacRemote Tailscale: %@", error.localizedDescription)
            }
        }
        mainWindow?.model.refreshLocal()
        return isTailnetOnline
    }

    private static let peerItemTag = 100

    private func makePeerItems() -> [NSMenuItem] {
        if peers.isEmpty {
            let item = NSMenuItem(title: discoveryMessage, action: nil, keyEquivalent: "")
            item.tag = Self.peerItemTag
            return [item]
        }
        return peers.map { peer in
            let incoming = host.media.isControlled(by: peer.id)
            let title: String
            if incoming { title = AppLanguage.t("menu.controlling", ["name": peer.name]) }
            else if peer.available { title = peer.name }
            else { title = AppLanguage.t("menu.unavailable", ["name": peer.name]) }
            let item = NSMenuItem(title: title,
                                  action: peer.available ? #selector(openDesktop(_:)) : nil,
                                  keyEquivalent: "")
            item.target = self
            item.representedObject = peer.id
            item.tag = Self.peerItemTag
            return item
        }
    }

    private func updatePeerItemsInPlace(in menu: NSMenu) {
        let desired = makePeerItems()
        let existingIndices = menu.items.indices.filter { menu.items[$0].tag == Self.peerItemTag }
        guard let firstIndex = existingIndices.first else { return }

        if existingIndices.count == desired.count {
            for (idx, next) in zip(existingIndices, desired) {
                let current = menu.items[idx]
                if current.title != next.title { current.title = next.title }
                if current.action != next.action { current.action = next.action }
                current.target = next.target
                current.representedObject = next.representedObject
            }
            return
        }

        for idx in existingIndices.reversed() {
            menu.removeItem(at: idx)
        }
        for (offset, item) in desired.enumerated() {
            menu.insertItem(item, at: firstIndex + offset)
        }
    }

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        let title = startupError ?? (host.access == nil
            ? AppLanguage.t("menu.local")
            : AppLanguage.t("menu.connected", ["count": "\(host.media.sessionCount)"]))
        menu.addItem(withTitle: title, action: nil, keyEquivalent: "")
        menu.addItem(.separator())
        for item in makePeerItems() {
            menu.addItem(item)
        }
        menu.addItem(.separator())
        menu.addItem(withTitle: AppLanguage.t("menu.open"), action: #selector(openMainWindow), keyEquivalent: ",").target = self
        menu.addItem(withTitle: AppLanguage.t("menu.password"), action: #selector(changePassword), keyEquivalent: "").target = self
        let preLoginItem = menu.addItem(withTitle: AppLanguage.t("menu.preLogin"), action: #selector(togglePreLogin), keyEquivalent: "")
        preLoginItem.target = self
        preLoginItem.state = PreLoginAccess.isEnabled ? .on : .off
        preLoginItem.toolTip = AppLanguage.t("menu.preLoginHelp")
        if host.networkError != nil {
            menu.addItem(withTitle: AppLanguage.t("menu.connectTailscale"), action: #selector(connectAgain), keyEquivalent: "").target = self
        }
        let updateTitle: String?
        switch updater.state {
        case .available(let release):
            updateTitle = AppLanguage.t("menu.updateAvailable", ["version": release.version])
        case .downloading(let version, let progress):
            updateTitle = AppLanguage.t("update.downloading", ["version": version, "pct": "\(Int(progress * 100))"])
        case .verifying:
            updateTitle = AppLanguage.t("update.verifying")
        case .installing:
            updateTitle = AppLanguage.t("update.installing")
        case .idle, .checking, .error:
            updateTitle = nil
        }
        if let updateTitle {
            menu.addItem(withTitle: updateTitle, action: #selector(checkForUpdates), keyEquivalent: "").target = self
        }
        menu.addItem(.separator())
        menu.addItem(withTitle: AppLanguage.t("menu.quit"), action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
    }

    /// Turns remote access at the login window on or off. The root daemon does the
    /// work, so Remote Unlock has to be on; the error says so when it is not.
    @objc private func togglePreLogin() {
        let enable = !PreLoginAccess.isEnabled
        do {
            try PreLoginControl.setEnabled(enable)
        } catch let error as PreLoginError where error.cancelled {
            return
        } catch {
            NonModalAlert.presentError(
                tag: "prelogin-error",
                title: AppLanguage.t("alert.preLoginFailed"),
                summary: error.localizedDescription,
                context: "Remote access at the login window (LaunchAgent \(PreLoginAccess.agentLabel))",
                rawError: error.localizedDescription,
                status: "action=\(enable ? "enable" : "disable"), remoteUnlock=\(HubViewModel.serviceStatusName(PrivilegedDaemonService.service.status))"
            )
            return
        }
        guard enable else { return }
        PreLoginSync.shared.refresh(force: true)
        NSApp.activate(ignoringOtherApps: true)
        let alert = NSAlert()
        alert.messageText = AppLanguage.t("alert.preLoginOnTitle")
        var text = AppLanguage.t("alert.preLoginOnBody")
        if PreLoginControl.fileVaultIsOn() == true {
            text += "\n\n" + AppLanguage.t("alert.preLoginFileVault")
        }
        if server?.hasPassword != true {
            text += "\n\n" + AppLanguage.t("alert.preLoginNoPassword")
        }
        alert.informativeText = text
        alert.addButton(withTitle: AppLanguage.t("update.ok"))
        alert.runModal()
    }

    @objc private func changePassword() {
        NSApp.activate(ignoringOtherApps: true)
        let alert = NSAlert()
        alert.messageText = AppLanguage.t("menu.password")
        alert.informativeText = AppLanguage.t("password.info")
        let first = NSSecureTextField(frame: NSRect(x: 0, y: 34, width: 300, height: 25))
        let second = NSSecureTextField(frame: NSRect(x: 0, y: 0, width: 300, height: 25))
        first.placeholderString = AppLanguage.t("password.new")
        second.placeholderString = AppLanguage.t("password.confirm")
        let fields = NSView(frame: NSRect(x: 0, y: 0, width: 300, height: 59))
        fields.addSubview(first)
        fields.addSubview(second)
        first.nextKeyView = second
        alert.accessoryView = fields
        alert.window.initialFirstResponder = first
        alert.addButton(withTitle: AppLanguage.t("password.save"))
        alert.addButton(withTitle: AppLanguage.t("password.cancel"))
        while alert.runModal() == .alertFirstButtonReturn {
            guard first.stringValue.utf8.elementsEqual(second.stringValue.utf8),
                  let record = RemotePassword.verifier(for: first.stringValue) else {
                alert.informativeText = AppLanguage.t("password.invalid")
                continue
            }
            first.stringValue = ""
            second.stringValue = ""
            Task {
                do {
                    try await server.setPassword(record)
                    hubModel?.passwordSet = true
                } catch { NSAlert(error: error).runModal() }
            }
            break
        }
    }

    @objc private func checkForUpdates() {
        showMainWindow(refreshPeers: false)
        switch updater.state {
        case .available(let release):
            updater.presentAvailableUpdate(release)
        case .idle, .error:
            updater.checkForUpdates(manual: true)
        case .checking, .downloading, .verifying, .installing:
            break
        }
    }

    func menuWillOpen(_ menu: NSMenu) {
        menuDiscoveryGen &+= 1
        openMenu = menu
        let gen = menuDiscoveryGen
        PeerDiscovery.discover(recent: recent) { [weak self] result in
            DispatchQueue.main.async {
                guard let self, let menu = self.openMenu, self.menuDiscoveryGen == gen else { return }
                switch result {
                case .success(let found):
                    self.peers = found
                    self.discoveryMessage = AppLanguage.t("menu.noPeers")
                case .failure(let error):
                    self.peers = []
                    self.discoveryMessage = error.localizedDescription
                }
                self.updatePeerItemsInPlace(in: menu)
            }
        }
    }

    func menuDidClose(_ menu: NSMenu) {
        menuDiscoveryGen &+= 1
        if openMenu === menu { openMenu = nil }
    }

    @objc private func openDesktop(_ sender: NSMenuItem) {
        guard let id = sender.representedObject as? String else { return }
        openPeer(id: id, fallbackTitle: sender.title)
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

    nonisolated static func isRecognizedChromiumAppModeBundleID(_ bundleID: String) -> Bool {
        let lower = bundleID.lowercased()
        return chromiumAppModeBundleIDs.contains { $0.lowercased() == lower }
    }

    nonisolated static func resolveViewerAppModeTarget(
        for url: URL,
        appURLForBundleID: (String) -> URL? = { NSWorkspace.shared.urlForApplication(withBundleIdentifier: $0) },
        defaultAppURL: (URL) -> URL? = { NSWorkspace.shared.urlForApplication(toOpen: $0) },
        bundleIDForAppURL: (URL) -> String? = { Bundle(url: $0)?.bundleIdentifier }
    ) -> (appURL: URL, bundleID: String)? {
        if let appURL = defaultAppURL(url),
           let bundleID = bundleIDForAppURL(appURL),
           isRecognizedChromiumAppModeBundleID(bundleID) {
            return (appURL, bundleID)
        }
        for candidateID in chromiumAppModeBundleIDs {
            if let appURL = appURLForBundleID(candidateID),
               let resolvedID = bundleIDForAppURL(appURL),
               isRecognizedChromiumAppModeBundleID(resolvedID) {
                return (appURL, resolvedID)
            }
        }
        return nil
    }

    private static let windowMenuTitles = [
        "Window", "窗口", "視窗", "ウィンドウ", "윈도우",
        "Fenster", "Fenêtre", "Ventana", "Finestra", "Janela",
        "Окно", "Okno", "Venster", "Fönster", "Vindue", "Ikkuna", "Pencere"
    ]

    private static func axString(_ el: AXUIElement, _ attr: String) -> String? {
        var ref: CFTypeRef?
        guard AXUIElementCopyAttributeValue(el, attr as CFString, &ref) == .success else { return nil }
        return ref as? String
    }

    private static func axElements(_ el: AXUIElement, _ attr: String) -> [AXUIElement]? {
        var ref: CFTypeRef?
        guard AXUIElementCopyAttributeValue(el, attr as CFString, &ref) == .success else { return nil }
        return ref as? [AXUIElement]
    }

    private static func matchesViewerTitle(_ title: String, prefixes: [String]) -> Bool {
        let lower = title.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard lower.contains("cokacremote") else { return false }
        return prefixes.contains { lower.hasPrefix($0) }
    }

    private func focusViewerWindowViaWindowMenu(axApp: AXUIElement, app: NSRunningApplication, prefixes: [String]) -> Bool {
        var menuBarRef: CFTypeRef?
        guard AXUIElementCopyAttributeValue(axApp, kAXMenuBarAttribute as CFString, &menuBarRef) == .success,
              let menuBarRef,
              let barItems = Self.axElements(menuBarRef as! AXUIElement, kAXChildrenAttribute),
              !barItems.isEmpty else { return false }

        let windowBarItem = barItems.first { item in
            Self.axString(item, kAXTitleAttribute).map { Self.windowMenuTitles.contains($0) } ?? false
        } ?? (barItems.count >= 2 ? barItems[barItems.count - 2] : nil)
        guard let windowBarItem,
              let windowMenu = Self.axElements(windowBarItem, kAXChildrenAttribute)?.first,
              let menuItems = Self.axElements(windowMenu, kAXChildrenAttribute) else { return false }

        for item in menuItems {
            guard let title = Self.axString(item, kAXTitleAttribute),
                  Self.matchesViewerTitle(title, prefixes: prefixes) else { continue }
            if let children = Self.axElements(item, kAXChildrenAttribute), !children.isEmpty { continue }
            if AXUIElementPerformAction(item, kAXPressAction as CFString) == .success {
                app.activate(options: [.activateIgnoringOtherApps])
                return true
            }
        }
        return false
    }

    private func focusExistingViewerWindow(peerName: String, host: String?) -> Bool {
        guard AXIsProcessTrusted() else { return false }
        let prefixes = [peerName, host]
            .compactMap { $0?.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .map { $0.lowercased() + " \u{00B7}" }
        guard !prefixes.isEmpty else { return false }
        for app in NSWorkspace.shared.runningApplications {
            guard let bid = app.bundleIdentifier,
                  Self.isRecognizedChromiumAppModeBundleID(bid) || bid == "com.apple.Safari" else { continue }
            let axApp = AXUIElementCreateApplication(app.processIdentifier)
            if let windows = Self.axElements(axApp, kAXWindowsAttribute) {
                for window in windows {
                    guard let title = Self.axString(window, kAXTitleAttribute),
                          Self.matchesViewerTitle(title, prefixes: prefixes) else { continue }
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
            // Check the app's Window menu for windows in fullscreen Spaces.
            if focusViewerWindowViaWindowMenu(axApp: axApp, app: app, prefixes: prefixes) {
                return true
            }
        }
        return false
    }

    private var openingPeerIDs: [String] = [] {
        didSet { hubModel?.connectingPeerIDs = openingPeerIDs }
    }
    private weak var hubModel: HubViewModel?

    private func openViewerURL(
        _ url: URL,
        peerName: String,
        completion: @escaping @MainActor ((opened: Bool, focusedExisting: Bool)) -> Void
    ) {
        if focusExistingViewerWindow(peerName: peerName, host: url.host) {
            completion((true, true))
            return
        }
        if let target = Self.resolveViewerAppModeTarget(for: url),
           let bundle = Bundle(url: target.appURL) {
            let isRunning = !NSRunningApplication.runningApplications(withBundleIdentifier: target.bundleID).isEmpty
            if isRunning, let executable = bundle.executableURL {
                let proc = Process()
                proc.executableURL = executable
                proc.arguments = ["--app=\(url.absoluteString)"]
                proc.standardOutput = FileHandle.nullDevice
                proc.standardError = FileHandle.nullDevice
                if (try? proc.run()) != nil {
                    completion((true, false))
                    return
                }
            } else {
                let config = NSWorkspace.OpenConfiguration()
                config.arguments = ["--app=\(url.absoluteString)"]
                config.activates = true
                NSWorkspace.shared.openApplication(at: target.appURL, configuration: config) { app, _ in
                    DispatchQueue.main.async {
                        if app != nil {
                            completion((true, false))
                        } else {
                            completion((NSWorkspace.shared.open(url), false))
                        }
                    }
                }
                return
            }
        }
        completion((NSWorkspace.shared.open(url), false))
    }

    private func openPeer(id: String, fallbackTitle: String) {
        guard !openingPeerIDs.contains(id) else { return }
        openingPeerIDs.append(id)
        let presentError: @MainActor (Error) -> Void = { [weak self] error in
            guard let self else { return }
            self.openingPeerIDs.removeAll { $0 == id }
            NonModalAlert.presentError(
                tag: "open-peer-failed",
                title: AppLanguage.t("alert.openFailed", ["name": fallbackTitle]),
                summary: AppLanguage.t("alert.checkTailscale"),
                context: "Open remote desktop (\(fallbackTitle))",
                rawError: error.localizedDescription,
                status: "peer=\(fallbackTitle), tailscaleConnected=\(self.host.access != nil), networkError=\(self.host.networkError ?? "none")"
            )
        }
        TSAccess.peers { [weak self] result in
            DispatchQueue.main.async {
                guard let self else { return }
                switch result {
                case .failure(let error):
                    presentError(error)
                case .success(let nodes):
                    guard let node = nodes.first(where: { $0.ID == id && $0.Online }),
                          let url = node.url else {
                        presentError(CocoaError(.fileNoSuchFile))
                        return
                    }
                    let peerName = self.peers.first { $0.id == id }?.name ?? fallbackTitle
                    self.openViewerURL(url, peerName: peerName) { [weak self] openResult in
                        guard let self else { return }
                        guard openResult.opened else {
                            self.openingPeerIDs.removeAll { $0 == id }
                            return
                        }
                        self.recent[id] = peerName
                        self.hubModel?.setPeerViewing(id: id, viewing: true)
                        let cooldown: TimeInterval = openResult.focusedExisting ? 0.5 : 3.0
                        DispatchQueue.main.asyncAfter(deadline: .now() + cooldown) { [weak self] in
                            PeerDiscovery.probeViewing(url: url) { actual in
                                DispatchQueue.main.async {
                                    guard let self else { return }
                                    if let actual {
                                        self.hubModel?.setPeerViewing(id: id, viewing: actual)
                                    }
                                    self.openingPeerIDs.removeAll { $0 == id }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    @objc func openMainWindow() {
        showMainWindow(refreshPeers: true)
    }

    func showMainWindow(refreshPeers: Bool) {
        if mainWindow == nil {
            let model = HubViewModel(
                host: host,
                updater: updater,
                onSyncTailnet: { [weak self] done in
                    Task {
                        await self?.syncTailnetStatus()
                        done()
                    }
                },
                onOpenPeer: { [weak self] peer in self?.openPeer(id: peer.id, fallbackTitle: peer.name) },
                onPeersUpdated: { [weak self] found in
                    self?.peers = found
                    self?.discoveryMessage = AppLanguage.t("menu.noPeers")
                },
                readRecent: { [weak self] in self?.recent ?? [:] }
            )
            model.connectingPeerIDs = openingPeerIDs
            model.onSetPassword = { [weak self] in self?.changePassword() }
            hubModel = model
            mainWindow = MainWindowController(model: model)
        }
        if let server { hubModel?.passwordSet = server.hasPassword }
        mainWindow?.show(refreshPeers: refreshPeers)
    }

    @objc private func connectAgain() { Task { await connectTailnet() } }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        openMainWindow()
        return false
    }

    private static func makeStatusBarIcon() -> NSImage {
        let image = NSImage(size: NSSize(width: 18, height: 18), flipped: true) { _ in
            guard let ctx = NSGraphicsContext.current?.cgContext else { return false }
            NSColor.black.setStroke()
            // The app icon's symbol (two linked screens) on its 1024-unit grid, where it
            // spans x 153...870 and y 205...818, fitted into an 18x18pt template image.
            let scale: CGFloat = 16.0 / 717.0
            ctx.translateBy(x: 1.0 - 153.0 * scale, y: (18.0 - 613.0 * scale) * 0.5 - 205.0 * scale)
            ctx.scaleBy(x: scale, y: scale)
            ctx.setLineCap(.round)
            ctx.setLineJoin(.round)
            ctx.setLineWidth(62)

            let r: CGFloat = 60
            let screens = CGMutablePath()
            // Back screen, open at its bottom-right corner...
            screens.move(to: CGPoint(x: 634, y: 436))
            screens.addLine(to: CGPoint(x: 634, y: 231 + r))
            screens.addQuadCurve(to: CGPoint(x: 634 - r, y: 231), control: CGPoint(x: 634, y: 231))
            screens.addLine(to: CGPoint(x: 179 + r, y: 231))
            screens.addQuadCurve(to: CGPoint(x: 179, y: 231 + r), control: CGPoint(x: 179, y: 231))
            screens.addLine(to: CGPoint(x: 179, y: 586 - r))
            screens.addQuadCurve(to: CGPoint(x: 179 + r, y: 586), control: CGPoint(x: 179, y: 586))
            screens.addLine(to: CGPoint(x: 440, y: 586))
            // ...joined diagonally to the front screen, open at its top-left corner.
            screens.addLine(to: CGPoint(x: 600, y: 436))
            screens.addLine(to: CGPoint(x: 844 - r, y: 436))
            screens.addQuadCurve(to: CGPoint(x: 844, y: 436 + r), control: CGPoint(x: 844, y: 436))
            screens.addLine(to: CGPoint(x: 844, y: 792 - r))
            screens.addQuadCurve(to: CGPoint(x: 844 - r, y: 792), control: CGPoint(x: 844, y: 792))
            screens.addLine(to: CGPoint(x: 388 + r, y: 792))
            screens.addQuadCurve(to: CGPoint(x: 388, y: 792 - r), control: CGPoint(x: 388, y: 792))
            screens.addLine(to: CGPoint(x: 388, y: 586))
            // The link crossing between them.
            screens.move(to: CGPoint(x: 432, y: 432))
            screens.addLine(to: CGPoint(x: 592, y: 592))
            ctx.addPath(screens)
            ctx.strokePath()
            return true
        }
        image.isTemplate = true
        image.accessibilityDescription = "CokacRemote"
        return image
    }
}
