import AppKit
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

    override func setUp() async throws {
        try await super.setUp()
        let app = NSApplication.shared
        if !Self.didFinishLaunching {
            app.setActivationPolicy(.accessory)
            app.finishLaunching()
            Self.didFinishLaunching = true
        }
        initialWindowIDs = Set(NSApp.windows.map { ObjectIdentifier($0) })
        updater = AppUpdater {
            let config = URLSessionConfiguration.ephemeral
            config.protocolClasses = [StubUpdaterURLProtocol.self]
            return config
        }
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
        try await super.tearDown()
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

    func testMenuCheckForUpdatesOpensWindowAndDisplaysDiscoveredUpdate() async throws {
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

        XCTAssertEqual(updater.state, .idle)
        XCTAssertNil(delegate.mainWindow)

        try clickMenuItem(titled: AppLanguage.t("menu.checkUpdates"))

        XCTAssertTrue(delegate.mainWindow?.window?.isVisible == true)
        let requested = await waitUntil { manifestRequested.value }
        XCTAssertTrue(requested, "Expected manifest request to start")
        XCTAssertEqual(updater.state, .checking)

        releaseManifest.signal()

        let expectedAvailableTip = AppLanguage.t("menu.updateAvailable", ["version": version])
        let showedAvailableButton = await waitUntil {
            self.updater.availableRelease?.version == version
                && self.hubViewController?.currentFooterUpdateView?.toolTip == expectedAvailableTip
        }
        XCTAssertTrue(showedAvailableButton, "Expected MainWindow footer to display discovered update button")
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
    }

    func testMenuCheckForUpdatesUpToDateAndErrorPresentAlertsAndReturnToIdle() async throws {
        // 1. Up-to-date manifest
        let upToDateManifest = manifestJSON(version: "0.0.1")
        StubUpdaterURLProtocol.installHandler { _, proto in
            proto.respond(headers: ["Content-Type": "application/json"], data: upToDateManifest)
        }

        try clickMenuItem(titled: AppLanguage.t("menu.checkUpdates"))

        XCTAssertTrue(delegate.mainWindow?.window?.isVisible == true)
        let showedUpToDateAlert = await waitUntil {
            self.updater.state == .idle && !self.floatingAlertWindows().isEmpty
        }
        XCTAssertTrue(showedUpToDateAlert, "Expected up-to-date NonModalAlert and .idle state")
        closeFloatingAlerts()

        // 2. Manifest HTTP 500 error
        StubUpdaterURLProtocol.installHandler { _, proto in
            proto.respond(status: 500)
        }

        try clickMenuItem(titled: AppLanguage.t("menu.checkUpdates"))

        let showedErrorAlert = await waitUntil {
            self.updater.state == .idle && !self.floatingAlertWindows().isEmpty
        }
        XCTAssertTrue(showedErrorAlert, "Expected check-failed NonModalAlert and .idle state")
        closeFloatingAlerts()
    }
}
