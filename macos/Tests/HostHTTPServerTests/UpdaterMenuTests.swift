import AppKit
import CommonCrypto
import Foundation
import XCTest
@testable import TailRemote

private final class Locked<Value>: @unchecked Sendable {
    private let lock = NSLock()
    private var storage: Value

    init(_ value: Value) { storage = value }

    var value: Value {
        get { lock.withLock { storage } }
        set { lock.withLock { storage = newValue } }
    }

    func withLock<R>(_ body: (inout Value) -> R) -> R {
        lock.withLock { body(&storage) }
    }
}

private final class StubUpdaterURLProtocol: URLProtocol, @unchecked Sendable {
    typealias Handler = @Sendable (URLRequest, StubUpdaterURLProtocol) -> Void

    private static let lock = NSLock()
    private static var handler: Handler?

    private let stateLock = NSLock()
    private var stopped = false

    static func installHandler(_ next: Handler?) {
        lock.withLock { handler = next }
    }

    private func performIfActive(_ work: () -> Void) {
        stateLock.withLock {
            guard !stopped else { return }
            work()
        }
    }

    func respond(status: Int = 200, headers: [String: String]? = nil, data: Data? = nil, finish: Bool = true) {
        guard let url = request.url,
              let response = HTTPURLResponse(url: url, statusCode: status, httpVersion: nil, headerFields: headers) else { return }
        performIfActive {
            self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            if let data { self.client?.urlProtocol(self, didLoad: data) }
            if finish { self.client?.urlProtocolDidFinishLoading(self) }
        }
    }

    func sendAndFinish(_ data: Data) {
        performIfActive {
            self.client?.urlProtocol(self, didLoad: data)
            self.client?.urlProtocolDidFinishLoading(self)
        }
    }

    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        let currentHandler = Self.lock.withLock { Self.handler }
        guard let currentHandler else {
            performIfActive { self.client?.urlProtocol(self, didFailWithError: URLError(.unknown)) }
            return
        }
        currentHandler(request, self)
    }

    override func stopLoading() {
        stateLock.withLock { stopped = true }
    }
}

@MainActor
final class UpdaterMenuTests: XCTestCase {
    private static var didFinishLaunching = false
    private var delegate: AppDelegate!
    private var updater: AppUpdater!
    private var initialWindowIDs: Set<ObjectIdentifier> = []
    private var fixtureRoot: URL!
    private var defaultExecutableURL: URL!

    override func setUp() async throws {
        try await super.setUp()
        let app = NSApplication.shared
        if !Self.didFinishLaunching {
            app.setActivationPolicy(.accessory)
            app.finishLaunching()
            Self.didFinishLaunching = true
        }
        initialWindowIDs = Set(NSApp.windows.map { ObjectIdentifier($0) })
        fixtureRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("TailRemote-UpdaterTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: fixtureRoot, withIntermediateDirectories: true)
        let defaultApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("Applications/TailRemote.app", isDirectory: true),
            version: "2.0.0"
        )
        defaultExecutableURL = defaultApp.appendingPathComponent("Contents/MacOS/TailRemote")
        let execURL = defaultExecutableURL!
        updater = AppUpdater(
            makeSessionConfiguration: {
                let config = URLSessionConfiguration.ephemeral
                config.protocolClasses = [StubUpdaterURLProtocol.self]
                return config
            },
            executableURLProvider: { execURL }
        )
        delegate = AppDelegate(updater: updater)
    }

    override func tearDown() async throws {
        StubUpdaterURLProtocol.installHandler(nil)
        delegate?.mainWindow?.window?.close()
        for window in NSApp.windows where !initialWindowIDs.contains(ObjectIdentifier(window)) {
            if window.level == .floating {
                dismissAlertWindow(window)
            } else {
                window.close()
            }
        }
        delegate = nil
        updater = nil
        if let fixtureRoot {
            try? FileManager.default.removeItem(at: fixtureRoot)
            self.fixtureRoot = nil
        }
        defaultExecutableURL = nil
        try await super.tearDown()
    }

    @discardableResult
    private func createAppBundle(
        at appURL: URL,
        version: String? = "2.0.0",
        bundleID: String = InstalledAppBundle.expectedBundleIdentifier,
        packageType: String = InstalledAppBundle.expectedPackageType,
        executableName: String = "TailRemote",
        actualExecutableName: String? = nil,
        adHocSign: Bool = false
    ) throws -> URL {
        let fm = FileManager.default
        let contentsURL = appURL.appendingPathComponent("Contents", isDirectory: true)
        let macosURL = contentsURL.appendingPathComponent("MacOS", isDirectory: true)
        try fm.createDirectory(at: macosURL, withIntermediateDirectories: true)

        var plist: [String: Any] = [
            "CFBundleIdentifier": bundleID,
            "CFBundlePackageType": packageType,
            "CFBundleExecutable": executableName,
        ]
        if let version {
            plist["CFBundleShortVersionString"] = version
        }
        let plistData = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
        try plistData.write(to: contentsURL.appendingPathComponent("Info.plist"))

        let binName = actualExecutableName ?? executableName
        let execURL = macosURL.appendingPathComponent(binName)
        if adHocSign {
            try fm.copyItem(at: URL(fileURLWithPath: "/usr/bin/true"), to: execURL)
            let sign = Process()
            sign.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
            sign.arguments = ["--force", "--deep", "--sign", "-", appURL.path]
            try sign.run()
            sign.waitUntilExit()
            XCTAssertEqual(sign.terminationStatus, 0, "Expected ad-hoc codesign to succeed")
        } else {
            try Data("#!/bin/sh\nexit 0\n".utf8).write(to: execURL)
            try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: execURL.path)
        }
        return appURL
    }

    private func makeTestUpdater(executableURL: URL?) -> AppUpdater {
        AppUpdater(
            makeSessionConfiguration: {
                let config = URLSessionConfiguration.ephemeral
                config.protocolClasses = [StubUpdaterURLProtocol.self]
                return config
            },
            executableURLProvider: { executableURL }
        )
    }

    private func exitedPID() throws -> Int32 {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/true")
        try proc.run()
        proc.waitUntilExit()
        return proc.processIdentifier
    }

    private func sha256Hex(of fileURL: URL) throws -> String {
        let data = try Data(contentsOf: fileURL)
        var digest = [UInt8](repeating: 0, count: Int(CC_SHA256_DIGEST_LENGTH))
        data.withUnsafeBytes { ptr in
            if let base = ptr.baseAddress {
                CC_SHA256(base, CC_LONG(ptr.count), &digest)
            }
        }
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    private func zipDirectory(_ dirURL: URL, to zipURL: URL) throws {
        let ditto = Process()
        ditto.executableURL = URL(fileURLWithPath: "/usr/bin/ditto")
        ditto.arguments = ["-c", "-k", "--keepParent", dirURL.path, zipURL.path]
        try ditto.run()
        ditto.waitUntilExit()
        XCTAssertEqual(ditto.terminationStatus, 0, "Expected ditto zip creation to succeed")
    }

    private func manifestJSON(version: String) -> Data {
        let payload: [String: Any] = [
            "version": version,
            "notes": "Test release notes",
            "platforms": [
                "macos": [
                    "version": version,
                    "url": "https://updates.tailremote.com/downloads/TailRemote-\(version).zip",
                    "sha256": String(repeating: "a", count: 64),
                ],
            ],
        ]
        return try! JSONSerialization.data(withJSONObject: payload)
    }

    private func clickMenuItem(
        file: StaticString = #filePath,
        line: UInt = #line,
        matching predicate: (NSMenuItem) -> Bool
    ) throws {
        let menu = NSMenu()
        delegate.menuNeedsUpdate(menu)
        let index = try XCTUnwrap(menu.items.firstIndex(where: predicate), "Expected matching menu item", file: file, line: line)
        menu.performActionForItem(at: index)
    }

    private func clickMenuItem(titled title: String, file: StaticString = #filePath, line: UInt = #line) throws {
        try clickMenuItem(file: file, line: line) { $0.title == title }
    }

    private func waitUntil(
        timeout: TimeInterval = 5.0,
        _ condition: @escaping @MainActor () -> Bool
    ) async -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if condition() { return true }
            try? await Task.sleep(for: .milliseconds(25))
        }
        return condition()
    }

    private var hubViewController: HubViewController? {
        delegate.mainWindow?.window?.contentViewController as? HubViewController
    }

    private func floatingAlertWindows() -> [NSWindow] {
        NSApp.windows.filter {
            !initialWindowIDs.contains(ObjectIdentifier($0))
                && $0 !== delegate.mainWindow?.window
                && $0.isVisible
                && $0.level == .floating
        }
    }

    private func dismissAlertWindow(_ window: NSWindow) {
        func findButton(in view: NSView) -> NSButton? {
            if let button = view as? NSButton { return button }
            for sub in view.subviews {
                if let found = findButton(in: sub) { return found }
            }
            return nil
        }
        if let contentView = window.contentView, let button = findButton(in: contentView) {
            button.performClick(nil)
        } else {
            window.orderOut(nil)
        }
    }

    private func closeFloatingAlerts() {
        for window in floatingAlertWindows() {
            dismissAlertWindow(window)
        }
    }

    func testMenuUpdateAvailableStartsInstallAndShowsProgress() async throws {
        let version = "99.0.0"
        let manifestURL = AppUpdater.manifestURL
        let manifestData = manifestJSON(version: version)
        let downloadStarted = Locked(false)
        let releaseDownload = DispatchSemaphore(value: 0)
        defer { releaseDownload.signal() }

        StubUpdaterURLProtocol.installHandler { request, proto in
            if request.url == manifestURL {
                proto.respond(headers: ["Content-Type": "application/json"], data: manifestData)
                return
            }
            proto.respond(headers: ["Content-Length": "4096"], data: Data(repeating: 0x41, count: 2048), finish: false)
            downloadStarted.value = true
            DispatchQueue.global().async {
                _ = releaseDownload.wait(timeout: .now() + 5)
                proto.sendAndFinish(Data(repeating: 0x42, count: 2048))
            }
        }

        // Background discovery populates .available while MainWindow is closed.
        await updater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(updater.availableRelease?.version, version)
        XCTAssertNil(delegate.mainWindow)

        try clickMenuItem(titled: AppLanguage.t("menu.updateAvailable", ["version": version]))

        XCTAssertTrue(delegate.mainWindow?.window?.isVisible == true)
        if case .downloading(let activeVersion, _) = updater.state {
            XCTAssertEqual(activeVersion, version)
        } else {
            XCTFail("Expected .downloading state immediately after clicking Update Available, got \(updater.state)")
        }

        let started = await waitUntil { downloadStarted.value }
        XCTAssertTrue(started, "Expected download request to start")

        let showedProgressRing = await waitUntil {
            guard let ring = self.hubViewController?.currentFooterUpdateView as? CustomDrawView,
                  let tip = ring.toolTip else { return false }
            return tip.contains(version) && tip.contains("%")
        }
        XCTAssertTrue(showedProgressRing, "Expected footer progress ring with version and percentage tooltip")

        // Release download with intentionally mismatched SHA-256 so real verifySHA256 fails safely.
        releaseDownload.signal()

        let reachedErrorState = await waitUntil {
            if case .error = self.updater.state {
                return self.hubViewController?.currentFooterUpdateView is HubActionControl
            }
            return false
        }
        XCTAssertTrue(reachedErrorState, "Expected SHA-256 verification failure to transition footer to retry button")
    }

    func testMenuHidesUpdateItemWhenIdleCheckingOrError() async throws {
        let version = "99.1.0"
        let manifestData = manifestJSON(version: version)
        let manifestRequested = Locked(false)
        let releaseManifest = DispatchSemaphore(value: 0)
        defer { releaseManifest.signal() }

        StubUpdaterURLProtocol.installHandler { _, proto in
            manifestRequested.value = true
            DispatchQueue.global().async {
                _ = releaseManifest.wait(timeout: .now() + 5)
                proto.respond(headers: ["Content-Type": "application/json"], data: manifestData)
            }
        }

        func menuTitles() -> [String] {
            let menu = NSMenu()
            delegate.menuNeedsUpdate(menu)
            return menu.items.map(\.title)
        }

        let checkTitle = AppLanguage.t("menu.checkUpdates")
        let availableTitle = AppLanguage.t("menu.updateAvailable", ["version": version])

        // 1. Idle: no update item in menu bar
        XCTAssertEqual(updater.state, .idle)
        XCTAssertFalse(menuTitles().contains(checkTitle))
        XCTAssertFalse(menuTitles().contains(availableTitle))

        // 2. Checking: still hidden
        let checkTask = Task { await updater.checkForUpdates(manual: true, showAlerts: false) }
        let requested = await waitUntil { manifestRequested.value }
        XCTAssertTrue(requested)
        XCTAssertEqual(updater.state, .checking)
        XCTAssertFalse(menuTitles().contains(checkTitle))
        XCTAssertFalse(menuTitles().contains(availableTitle))

        // 3. Available: Update Available item appears dynamically
        releaseManifest.signal()
        _ = await checkTask.value
        XCTAssertTrue(menuTitles().contains(availableTitle))
        XCTAssertFalse(menuTitles().contains(checkTitle))
    }

    func testMenuClickDuringInFlightDownloadReopensWindowWithoutDuplicateDownload() async throws {
        let version = "99.2.0"
        let manifestURL = AppUpdater.manifestURL
        let manifestData = manifestJSON(version: version)
        let downloadCount = Locked(0)
        let downloadStarted = Locked(false)
        let releaseDownload = DispatchSemaphore(value: 0)
        defer { releaseDownload.signal() }

        StubUpdaterURLProtocol.installHandler { request, proto in
            if request.url == manifestURL {
                proto.respond(headers: ["Content-Type": "application/json"], data: manifestData)
                return
            }
            downloadCount.withLock { $0 += 1 }
            proto.respond(headers: ["Content-Length": "4096"], data: Data(repeating: 0x41, count: 1024), finish: false)
            downloadStarted.value = true
            DispatchQueue.global().async {
                _ = releaseDownload.wait(timeout: .now() + 5)
                proto.sendAndFinish(Data(repeating: 0x42, count: 3072))
            }
        }

        await updater.checkForUpdates(manual: false, showAlerts: false)
        try clickMenuItem(titled: AppLanguage.t("menu.updateAvailable", ["version": version]))
        let started = await waitUntil { downloadStarted.value }
        XCTAssertTrue(started, "Expected download to start")

        // Close MainWindow while download is still in flight.
        delegate.mainWindow?.window?.close()
        XCTAssertFalse(delegate.mainWindow?.window?.isVisible ?? true)

        try clickMenuItem { $0.title.contains(version) }

        XCTAssertTrue(delegate.mainWindow?.window?.isVisible == true)
        try? await Task.sleep(for: .milliseconds(50))
        XCTAssertEqual(downloadCount.value, 1, "Clicking in-flight update menu item must not start a second download")

        releaseDownload.signal()
        let finished = await waitUntil {
            if case .error = self.updater.state { return true }
            return false
        }
        XCTAssertTrue(finished, "Expected in-flight download to finish and reach error state")
        XCTAssertEqual(downloadCount.value, 1, "Clicking in-flight update menu item must not schedule a second download")

        // Error state hides the menu item again (retry lives in main window footer).
        let menu = NSMenu()
        delegate.menuNeedsUpdate(menu)
        XCTAssertFalse(menu.items.contains { $0.title == AppLanguage.t("menu.checkUpdates") || $0.title.contains(version) })
    }

    func testSemVerStrictness() {
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "2.0.0"))
        XCTAssertFalse(SemVer.isNewer("1.9.9", than: "2.0.0"))
        XCTAssertTrue(SemVer.isNewer("2.0.1", than: "2.0.0"))
        XCTAssertTrue(SemVer.isNewer("v2.1.0", than: "2.0.0"))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: ""))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "unknown"))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "1..0"))
        XCTAssertFalse(SemVer.isNewer("2.0.0", than: "garbage"))
        XCTAssertFalse(SemVer.isNewer("garbage", than: "2.0.0"))
    }

    func testExecutableSymlinkResolutionAndEqualVersionRejection() async throws {
        let fm = FileManager.default
        let realAppsDir = fixtureRoot.appendingPathComponent("RealApps", isDirectory: true)
        let realApp = try createAppBundle(
            at: realAppsDir.appendingPathComponent("TailRemote.app", isDirectory: true),
            version: "2.0.0"
        )
        let realExec = realApp.appendingPathComponent("Contents/MacOS/TailRemote")
        let brewBin = fixtureRoot.appendingPathComponent("homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)

        // Direct symlink from homebrew/bin/tailremote -> RealApps/TailRemote.app/Contents/MacOS/TailRemote
        let directLink = brewBin.appendingPathComponent("tailremote")
        try fm.createSymbolicLink(at: directLink, withDestinationURL: realExec)

        // Chained symlink
        let chainedLink = brewBin.appendingPathComponent("tailremote-chain")
        try fm.createSymbolicLink(at: chainedLink, withDestinationURL: directLink)

        // Symlinked .app parent directory
        let linkedAppsDir = fixtureRoot.appendingPathComponent("LinkedApps", isDirectory: true)
        try fm.createSymbolicLink(at: linkedAppsDir, withDestinationURL: realAppsDir)
        let viaLinkedApp = linkedAppsDir.appendingPathComponent("TailRemote.app/Contents/MacOS/TailRemote")

        let expectedCanonicalApp = try XCTUnwrap(InstalledAppBundle.resolve(executableURL: realExec))
        for candidate in [directLink, chainedLink, viaLinkedApp] {
            let resolved = InstalledAppBundle.resolve(executableURL: candidate)
            XCTAssertEqual(resolved, expectedCanonicalApp)
            XCTAssertEqual(resolved?.version, "2.0.0")
        }

        let symlinkUpdater = makeTestUpdater(executableURL: directLink)
        XCTAssertEqual(symlinkUpdater.currentVersion, "2.0.0")

        // Equal version (2.0.0) must stay idle
        let equalManifest = manifestJSON(version: "2.0.0")
        StubUpdaterURLProtocol.installHandler { _, proto in
            proto.respond(headers: ["Content-Type": "application/json"], data: equalManifest)
        }
        await symlinkUpdater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(symlinkUpdater.state, .idle)

        // Newer version (2.1.0) must become available
        let newerManifest = manifestJSON(version: "2.1.0")
        StubUpdaterURLProtocol.installHandler { _, proto in
            proto.respond(headers: ["Content-Type": "application/json"], data: newerManifest)
        }
        await symlinkUpdater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(symlinkUpdater.availableRelease?.version, "2.1.0")
    }

    func testOrdinaryDirectoryAndMalformedBundlesAreRejected() async throws {
        let fm = FileManager.default
        let brewBin = fixtureRoot.appendingPathComponent("ordinary/homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)
        let standaloneExec = brewBin.appendingPathComponent("tailremote")
        let brewSentinel = brewBin.appendingPathComponent("brew")
        let gitSentinel = brewBin.appendingPathComponent("git")
        try Data("#!/bin/sh\nexit 0\n".utf8).write(to: standaloneExec)
        try Data("brew-sentinel".utf8).write(to: brewSentinel)
        try Data("git-sentinel".utf8).write(to: gitSentinel)

        XCTAssertNil(InstalledAppBundle.resolve(executableURL: standaloneExec))
        let standaloneUpdater = makeTestUpdater(executableURL: standaloneExec)
        XCTAssertNotEqual(standaloneUpdater.currentVersion, "1.0.0")

        let networkHit = Locked(false)
        StubUpdaterURLProtocol.installHandler { _, proto in
            networkHit.value = true
            proto.respond(headers: ["Content-Type": "application/json"], data: Data())
        }

        // Automatic check stays quietly .idle without hitting network
        await standaloneUpdater.checkForUpdates(manual: false, showAlerts: false)
        XCTAssertEqual(standaloneUpdater.state, .idle)
        XCTAssertFalse(networkHit.value)

        // Manual check returns clear error without hitting network
        let manualError = await standaloneUpdater.checkForUpdates(manual: true, showAlerts: false)
        XCTAssertNotNil(manualError)
        XCTAssertEqual(standaloneUpdater.state, .idle)
        XCTAssertFalse(networkHit.value)

        // Direct install fails immediately before download and leaves sentinel files untouched
        let fakeRelease = UpdateRelease(
            version: "99.0.0",
            notes: "",
            urls: [URL(string: "https://updates.tailremote.com/downloads/TailRemote-99.0.0.zip")!],
            sha256: String(repeating: "a", count: 64)
        )
        standaloneUpdater.install(release: fakeRelease)
        if case .error = standaloneUpdater.state {} else {
            XCTFail("Expected .error when installing outside valid TailRemote.app, got \(standaloneUpdater.state)")
        }
        XCTAssertFalse(networkHit.value)
        XCTAssertEqual(try String(contentsOf: brewSentinel, encoding: .utf8), "brew-sentinel")
        XCTAssertEqual(try String(contentsOf: gitSentinel, encoding: .utf8), "git-sentinel")

        // Malformed bundles must be rejected
        let wrongID = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("WrongID.app", isDirectory: true),
            bundleID: "com.example.other"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: wrongID))

        let wrongType = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("WrongType.app", isDirectory: true),
            packageType: "FMWK"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: wrongType))

        let traversalExec = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("TraversalExec.app", isDirectory: true),
            executableName: "../MacOS/TailRemote",
            actualExecutableName: "TailRemote"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: traversalExec))

        let missingVersion = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("MissingVer.app", isDirectory: true),
            version: nil
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: missingVersion))

        let badVersion = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("BadVer.app", isDirectory: true),
            version: "not-a-semver"
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: badVersion))

        // Symlinked Info.plist must be rejected
        let symlinkPlistApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("SymlinkPlist.app", isDirectory: true)
        )
        let realPlistCopy = fixtureRoot.appendingPathComponent("external-Info.plist")
        let plistPath = symlinkPlistApp.appendingPathComponent("Contents/Info.plist")
        try fm.moveItem(at: plistPath, to: realPlistCopy)
        try fm.createSymbolicLink(at: plistPath, withDestinationURL: realPlistCopy)
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: symlinkPlistApp))

        // Symlinked .app bundle itself must be rejected by validate()
        let symlinkedApp = fixtureRoot.appendingPathComponent("Symlinked.app")
        try fm.createSymbolicLink(
            at: symlinkedApp,
            withDestinationURL: fixtureRoot.appendingPathComponent("Applications/TailRemote.app")
        )
        XCTAssertNil(InstalledAppBundle.validate(appBundleURL: symlinkedApp))
    }

    func testSwapHelperRejectsOrdinaryDirectorySymlinkAndWrongBundleID() throws {
        let fm = FileManager.default
        let deadPID = try exitedPID()

        // 1. Ordinary directory (homebrew/bin with sentinel files)
        let brewBin = fixtureRoot.appendingPathComponent("swap-reject/homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)
        let brewSentinel = brewBin.appendingPathComponent("brew")
        let gitSentinel = brewBin.appendingPathComponent("git")
        try Data("brew-ok".utf8).write(to: brewSentinel)
        try Data("git-ok".utf8).write(to: gitSentinel)

        let stage1 = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newApp1 = try createAppBundle(at: stage1.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let proc1 = try AppUpdater.launchSwapHelper(
            newAppURL: newApp1,
            targetAppURL: brewBin,
            stageDir: stage1,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        proc1.waitUntilExit()
        XCTAssertNotEqual(proc1.terminationStatus, 0)
        XCTAssertEqual(try String(contentsOf: brewSentinel, encoding: .utf8), "brew-ok")
        XCTAssertEqual(try String(contentsOf: gitSentinel, encoding: .utf8), "git-ok")
        XCTAssertFalse(fm.fileExists(atPath: stage1.path))
        let parentEntries = try fm.contentsOfDirectory(atPath: brewBin.deletingLastPathComponent().path)
        XCTAssertFalse(parentEntries.contains { $0.contains(".backup-") })

        // 2. Symlinked .app target
        let realTarget = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("swap-symlink/Real.app", isDirectory: true),
            version: "2.0.0"
        )
        let symlinkTarget = fixtureRoot.appendingPathComponent("swap-symlink/TailRemote.app")
        try fm.createSymbolicLink(at: symlinkTarget, withDestinationURL: realTarget)
        let stage2 = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newApp2 = try createAppBundle(at: stage2.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let proc2 = try AppUpdater.launchSwapHelper(
            newAppURL: newApp2,
            targetAppURL: symlinkTarget,
            stageDir: stage2,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        proc2.waitUntilExit()
        XCTAssertNotEqual(proc2.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: realTarget)?.version, "2.0.0")
        XCTAssertFalse(fm.fileExists(atPath: stage2.path))

        // 3. Wrong bundle ID .app target
        let otherApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("swap-wrongid/Other.app", isDirectory: true),
            version: "2.0.0",
            bundleID: "com.example.not-tailremote"
        )
        let stage3 = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newApp3 = try createAppBundle(at: stage3.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let proc3 = try AppUpdater.launchSwapHelper(
            newAppURL: newApp3,
            targetAppURL: otherApp,
            stageDir: stage3,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        proc3.waitUntilExit()
        XCTAssertNotEqual(proc3.terminationStatus, 0)
        XCTAssertTrue(fm.fileExists(atPath: otherApp.appendingPathComponent("Contents/Info.plist").path))
        XCTAssertFalse(fm.fileExists(atPath: stage3.path))
    }

    func testSwapHelperReplacesValidAppAndRollsBackOnRelaunchFailure() throws {
        let fm = FileManager.default
        let deadPID = try exitedPID()

        // Successful replacement preserving sibling homebrew/bin and CLI symlink
        let appsDir = fixtureRoot.appendingPathComponent("swap-ok/Applications", isDirectory: true)
        let targetApp = try createAppBundle(at: appsDir.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.0.0")
        let brewBin = fixtureRoot.appendingPathComponent("swap-ok/homebrew/bin", isDirectory: true)
        try fm.createDirectory(at: brewBin, withIntermediateDirectories: true)
        let brewSentinel = brewBin.appendingPathComponent("brew")
        try Data("brew-preserved".utf8).write(to: brewSentinel)
        let cliSymlink = brewBin.appendingPathComponent("tailremote")
        try fm.createSymbolicLink(at: cliSymlink, withDestinationURL: targetApp.appendingPathComponent("Contents/MacOS/TailRemote"))

        let stageSuccess = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newAppSuccess = try createAppBundle(at: stageSuccess.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")

        let okProc = try AppUpdater.launchSwapHelper(
            newAppURL: newAppSuccess,
            targetAppURL: targetApp,
            stageDir: stageSuccess,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/true"
        )
        okProc.waitUntilExit()
        XCTAssertEqual(okProc.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: targetApp)?.version, "2.1.0")
        XCTAssertEqual(InstalledAppBundle.resolve(executableURL: cliSymlink)?.version, "2.1.0")
        XCTAssertEqual(try String(contentsOf: brewSentinel, encoding: .utf8), "brew-preserved")
        XCTAssertFalse(fm.fileExists(atPath: stageSuccess.path))
        let remainingAfterSuccess = try fm.contentsOfDirectory(atPath: appsDir.path)
        XCTAssertFalse(remainingAfterSuccess.contains { $0.contains(".backup-") })

        // Rollback when relaunch fails (/usr/bin/false)
        let rollbackDir = fixtureRoot.appendingPathComponent("swap-rollback/Applications", isDirectory: true)
        let rollbackTarget = try createAppBundle(at: rollbackDir.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.0.0")
        let stageFail = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newAppFail = try createAppBundle(at: stageFail.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")

        let failProc = try AppUpdater.launchSwapHelper(
            newAppURL: newAppFail,
            targetAppURL: rollbackTarget,
            stageDir: stageFail,
            pid: deadPID,
            relaunchExecutable: "/usr/bin/false"
        )
        failProc.waitUntilExit()
        XCTAssertNotEqual(failProc.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: rollbackTarget)?.version, "2.0.0")
        XCTAssertFalse(fm.fileExists(atPath: stageFail.path))
        let remainingAfterRollback = try fm.contentsOfDirectory(atPath: rollbackDir.path)
        XCTAssertFalse(remainingAfterRollback.contains { $0.contains(".backup-") || $0.contains(".new-") })

        // Failed copy onto target volume must leave target untouched, clean up partial staging, and relaunch intact target
        let copyFailDir = fixtureRoot.appendingPathComponent("swap-copyfail/Applications", isDirectory: true)
        let copyFailTarget = try createAppBundle(at: copyFailDir.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.0.0")
        let stageCopyFail = fixtureRoot.appendingPathComponent("TailRemote-Update-\(UUID().uuidString)", isDirectory: true)
        let newAppCopyFail = try createAppBundle(at: stageCopyFail.appendingPathComponent("TailRemote.app", isDirectory: true), version: "2.1.0")
        let unreadableFile = newAppCopyFail.appendingPathComponent("Contents/unreadable.bin")
        try Data("secret".utf8).write(to: unreadableFile)
        try fm.setAttributes([.posixPermissions: 0o000], ofItemAtPath: unreadableFile.path)
        defer { try? fm.setAttributes([.posixPermissions: 0o644], ofItemAtPath: unreadableFile.path) }

        let relaunchMarker = fixtureRoot.appendingPathComponent("swap-copyfail/relaunch.txt")
        let relaunchRecorder = fixtureRoot.appendingPathComponent("swap-copyfail/record-relaunch.sh")
        try Data("#!/bin/sh\nprintf '%s' \"$1\" > \"\(relaunchMarker.path)\"\nexit 0\n".utf8).write(to: relaunchRecorder)
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: relaunchRecorder.path)

        let copyFailProc = try AppUpdater.launchSwapHelper(
            newAppURL: newAppCopyFail,
            targetAppURL: copyFailTarget,
            stageDir: stageCopyFail,
            pid: deadPID,
            relaunchExecutable: relaunchRecorder.path
        )
        copyFailProc.waitUntilExit()
        XCTAssertNotEqual(copyFailProc.terminationStatus, 0)
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: copyFailTarget)?.version, "2.0.0")
        XCTAssertEqual(try String(contentsOf: relaunchMarker, encoding: .utf8), copyFailTarget.path)
        XCTAssertFalse(fm.fileExists(atPath: stageCopyFail.path))
        let remainingAfterCopyFail = try fm.contentsOfDirectory(atPath: copyFailDir.path)
        XCTAssertFalse(remainingAfterCopyFail.contains { $0.contains(".backup-") || $0.contains(".new-") })
    }

    func testVerifyAndStageUpdateAcceptsSignedNewerAppAndRejectsInvalidArchive() throws {
        let fm = FileManager.default
        let installedAppURL = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("archive-test/Installed/TailRemote.app", isDirectory: true),
            version: "2.0.0",
            adHocSign: true
        )
        let installed = try XCTUnwrap(InstalledAppBundle.validate(appBundleURL: installedAppURL))

        // Valid ad-hoc signed 2.1.0 archive
        let validApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("archive-test/ValidSrc/TailRemote.app", isDirectory: true),
            version: "2.1.0",
            adHocSign: true
        )
        let validZip = fixtureRoot.appendingPathComponent("archive-test/valid.zip")
        try zipDirectory(validApp, to: validZip)
        let validHex = try sha256Hex(of: validZip)
        let staged = try AppUpdater.verifyAndStageUpdate(zipURL: validZip, expectedHex: validHex, installedApp: installed)
        defer { try? fm.removeItem(at: staged.stageDir) }
        XCTAssertEqual(InstalledAppBundle.validate(appBundleURL: staged.extractedApp)?.version, "2.1.0")

        // Wrong bundle ID archive must be rejected
        let wrongIDApp = try createAppBundle(
            at: fixtureRoot.appendingPathComponent("archive-test/WrongIDSrc/TailRemote.app", isDirectory: true),
            version: "2.1.0",
            bundleID: "com.example.imposter",
            adHocSign: true
        )
        let wrongIDZip = fixtureRoot.appendingPathComponent("archive-test/wrong-id.zip")
        try zipDirectory(wrongIDApp, to: wrongIDZip)
        let wrongIDHex = try sha256Hex(of: wrongIDZip)
        XCTAssertThrowsError(try AppUpdater.verifyAndStageUpdate(zipURL: wrongIDZip, expectedHex: wrongIDHex, installedApp: installed))

        // Symlinked .app inside archive must be rejected
        let symlinkSrcDir = fixtureRoot.appendingPathComponent("archive-test/SymlinkSrc", isDirectory: true)
        try fm.createDirectory(at: symlinkSrcDir, withIntermediateDirectories: true)
        let symlinkedApp = symlinkSrcDir.appendingPathComponent("TailRemote.app")
        try fm.createSymbolicLink(at: symlinkedApp, withDestinationURL: validApp)
        let symlinkZip = fixtureRoot.appendingPathComponent("archive-test/symlink.zip")
        let zipProc = Process()
        zipProc.executableURL = URL(fileURLWithPath: "/usr/bin/zip")
        zipProc.currentDirectoryURL = symlinkSrcDir
        zipProc.arguments = ["-y", symlinkZip.path, "TailRemote.app"]
        try zipProc.run()
        zipProc.waitUntilExit()
        XCTAssertEqual(zipProc.terminationStatus, 0, "Expected zip -y to preserve symlink entry")
        let symlinkHex = try sha256Hex(of: symlinkZip)
        XCTAssertThrowsError(try AppUpdater.verifyAndStageUpdate(zipURL: symlinkZip, expectedHex: symlinkHex, installedApp: installed))
    }
}
