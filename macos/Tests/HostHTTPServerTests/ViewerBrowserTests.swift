import Darwin
import Foundation
import XCTest
@testable import TailRemote

final class ViewerBrowserTests: XCTestCase {
    private let testURL = URL(string: "https://peer.tailnet.ts.net:7443")!
    private let secondURL = URL(string: "https://peer-b.tailnet.ts.net:7443")!
    private let testHost = "Mac-Studio.local"

    private func appURL(_ name: String) -> URL {
        URL(fileURLWithPath: "/Applications/\(name).app")
    }

    private func makeTempDir() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("tailremote-viewer-tests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        XCTAssertEqual(chmod(dir.path, 0o700), 0)
        addTeardownBlock { try? FileManager.default.removeItem(at: dir) }
        return dir
    }

    private func resolve(
        defaultBundleID: String?,
        installed: [String: URL]
    ) -> ViewerBrowserLauncher.Target? {
        let defaultURL = defaultBundleID.map { appURL("Default-\($0)") }
        var urlToID: [URL: String] = [:]
        for (bid, url) in installed {
            urlToID[url] = bid
        }
        if let defaultURL, let defaultBundleID {
            urlToID[defaultURL] = defaultBundleID
        }
        return ViewerBrowserLauncher.resolveTarget(
            for: testURL,
            appURLForBundleID: { installed[$0] },
            defaultAppURL: { _ in defaultURL },
            bundleIDForAppURL: { urlToID[$0] }
        )
    }

    private func makeProcArgs2(execPath: String, argv: [String], envp: [String] = []) -> Data {
        var data = Data()
        var argc = Int32(argv.count)
        withUnsafeBytes(of: &argc) { data.append(contentsOf: $0) }
        data.append(contentsOf: execPath.utf8)
        data.append(contentsOf: [0, 0, 0])
        for arg in argv {
            data.append(contentsOf: arg.utf8)
            data.append(0)
        }
        for env in envp {
            data.append(contentsOf: env.utf8)
            data.append(0)
        }
        return data
    }

    // MARK: - Browser Resolution

    func testRecognizedDefaultBrowserWinsOverInstalledChrome() {
        let installed: [String: URL] = [
            "com.google.Chrome": appURL("Google Chrome"),
            "com.microsoft.edgemac": appURL("Microsoft Edge"),
            "com.brave.Browser": appURL("Brave Browser"),
            "org.chromium.Chromium": appURL("Chromium"),
            "net.imput.helium": appURL("Helium"),
            "com.vivaldi.Vivaldi": appURL("Vivaldi")
        ]

        let recognizedDefaults = [
            "net.imput.helium",
            "com.vivaldi.Vivaldi",
            "com.vivaldi.Vivaldi.snapshot",
            "com.microsoft.edgemac",
            "com.microsoft.edgemac.Beta",
            "com.brave.Browser",
            "com.brave.Browser.nightly",
            "org.chromium.Chromium",
            "com.google.Chrome.beta",
            "NET.IMPUT.HELIUM"
        ]

        for bid in recognizedDefaults {
            let target = resolve(defaultBundleID: bid, installed: installed)
            XCTAssertEqual(target?.bundleID, bid, "Expected default browser \(bid) to win over Chrome")
        }
    }

    func testUnrecognizedDefaultsFallBackInPriorityOrder() {
        let excludedDefaults = [
            "com.apple.Safari",
            "org.mozilla.firefox",
            "com.operasoftware.Opera",
            "com.operasoftware.OperaGX",
            "company.thebrowser.Browser",
            "company.thebrowser.dia",
            "app.zen-browser.zen"
        ]

        let allInstalled: [String: URL] = [
            "com.google.Chrome": appURL("Google Chrome"),
            "com.microsoft.edgemac": appURL("Microsoft Edge"),
            "com.brave.Browser": appURL("Brave Browser"),
            "org.chromium.Chromium": appURL("Chromium"),
            "net.imput.helium": appURL("Helium"),
            "com.vivaldi.Vivaldi": appURL("Vivaldi")
        ]

        for bid in excludedDefaults {
            let target = resolve(defaultBundleID: bid, installed: allInstalled)
            XCTAssertEqual(target?.bundleID, "com.google.Chrome", "Expected excluded default \(bid) to fall back to Chrome")
        }

        let orderedFallbacks: [(String, URL)] = [
            ("com.google.Chrome", appURL("Google Chrome")),
            ("com.microsoft.edgemac", appURL("Microsoft Edge")),
            ("com.brave.Browser", appURL("Brave Browser")),
            ("org.chromium.Chromium", appURL("Chromium")),
            ("net.imput.helium", appURL("Helium")),
            ("com.vivaldi.Vivaldi", appURL("Vivaldi"))
        ]

        for startIndex in orderedFallbacks.indices {
            let subset = Dictionary(uniqueKeysWithValues: orderedFallbacks[startIndex...])
            let target = resolve(defaultBundleID: "com.apple.Safari", installed: subset)
            XCTAssertEqual(target?.bundleID, orderedFallbacks[startIndex].0)
        }
    }

    func testNoRecognizedBrowserInstalledReturnsNil() {
        XCTAssertNil(resolve(defaultBundleID: "com.apple.Safari", installed: [:]))
        XCTAssertNil(resolve(defaultBundleID: "company.thebrowser.Browser", installed: [:]))
    }

    // MARK: - Profile Key & Directory Isolation

    func testCanonicalProfileKeysAreDistinctAndSafe() {
        XCTAssertEqual(ViewerBrowserLauncher.canonicalProfileKey(for: "com.google.Chrome"), "com.google.chrome")
        XCTAssertEqual(ViewerBrowserLauncher.canonicalProfileKey(for: "com.google.Chrome.beta"), "com.google.chrome.beta")
        XCTAssertEqual(ViewerBrowserLauncher.canonicalProfileKey(for: "com.brave.Browser"), "com.brave.browser")
        XCTAssertEqual(ViewerBrowserLauncher.canonicalProfileKey(for: "com.microsoft.edgemac"), "com.microsoft.edgemac")
        XCTAssertEqual(ViewerBrowserLauncher.canonicalProfileKey(for: "NET.IMPUT.HELIUM"), "net.imput.helium")
        XCTAssertNil(ViewerBrowserLauncher.canonicalProfileKey(for: "../evil"))
        XCTAssertNil(ViewerBrowserLauncher.canonicalProfileKey(for: "com.apple.Safari"))
        XCTAssertNil(ViewerBrowserLauncher.canonicalProfileKey(for: ""))
    }

    func testPrepareProfileDirectoryCreatesPrivateDirsAndTightensAllManagedLevels() throws {
        let base = try makeTempDir().appendingPathComponent("Application Support", isDirectory: true)
        try FileManager.default.createDirectory(at: base, withIntermediateDirectories: true)
        XCTAssertEqual(chmod(base.path, 0o700), 0)

        let preTailRemote = base.appendingPathComponent("TailRemote", isDirectory: true)
        let preProfiles = preTailRemote.appendingPathComponent("ViewerProfiles", isDirectory: true)
        try FileManager.default.createDirectory(at: preProfiles, withIntermediateDirectories: true)
        XCTAssertEqual(chmod(preTailRemote.path, 0o755), 0)
        XCTAssertEqual(chmod(preProfiles.path, 0o755), 0)

        let chromeDir = try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base)
        let betaDir = try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome.beta", baseDirectory: base)
        XCTAssertNotEqual(chromeDir.path, betaDir.path)
        XCTAssertTrue(chromeDir.path.hasSuffix("/TailRemote/ViewerProfiles/com.google.chrome"))

        for dir in [
            preTailRemote.standardizedFileURL.resolvingSymlinksInPath(),
            preProfiles.standardizedFileURL.resolvingSymlinksInPath(),
            chromeDir,
            betaDir
        ] {
            var st = stat()
            XCTAssertEqual(lstat(dir.path, &st), 0)
            XCTAssertEqual(st.st_mode & 0o777, 0o700)
        }
    }

    func testPrepareProfileDirectoryRejectsWritableBaseSymlinksAndRegularFiles() throws {
        let base = try makeTempDir()
        let decoy = try makeTempDir()

        // Group/other writable base directory is rejected.
        XCTAssertEqual(chmod(base.path, 0o775), 0)
        XCTAssertThrowsError(try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base))
        XCTAssertEqual(chmod(base.path, 0o700), 0)

        // Symlink at TailRemote
        let tailRemoteLink = base.appendingPathComponent("TailRemote")
        try FileManager.default.createSymbolicLink(at: tailRemoteLink, withDestinationURL: decoy)
        XCTAssertThrowsError(try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base))
        try FileManager.default.removeItem(at: tailRemoteLink)

        // Symlink at ViewerProfiles
        let tailRemoteDir = base.appendingPathComponent("TailRemote", isDirectory: true)
        try FileManager.default.createDirectory(at: tailRemoteDir, withIntermediateDirectories: true)
        let profilesLink = tailRemoteDir.appendingPathComponent("ViewerProfiles")
        try FileManager.default.createSymbolicLink(at: profilesLink, withDestinationURL: decoy)
        XCTAssertThrowsError(try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base))
        try FileManager.default.removeItem(at: profilesLink)

        // Symlink at browser profile path does not alter decoy permissions
        let profilesDir = tailRemoteDir.appendingPathComponent("ViewerProfiles", isDirectory: true)
        try FileManager.default.createDirectory(at: profilesDir, withIntermediateDirectories: true)
        XCTAssertEqual(chmod(decoy.path, 0o755), 0)
        let browserLink = profilesDir.appendingPathComponent("com.google.chrome")
        try FileManager.default.createSymbolicLink(at: browserLink, withDestinationURL: decoy)
        XCTAssertThrowsError(try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base))
        var decoyStat = stat()
        XCTAssertEqual(lstat(decoy.path, &decoyStat), 0)
        XCTAssertEqual(decoyStat.st_mode & 0o777, 0o755, "Symlink rejection must never chmod target")
        try FileManager.default.removeItem(at: browserLink)

        // Regular file at browser profile path
        let regularFile = profilesDir.appendingPathComponent("com.google.chrome")
        XCTAssertTrue(FileManager.default.createFile(atPath: regularFile.path, contents: Data()))
        XCTAssertThrowsError(try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base))
    }

    // MARK: - Launch Arguments & Process Introspection

    func testLaunchArgumentsPreserveSpacesAndRequiredFlags() {
        let profileDir = URL(fileURLWithPath: "/Users/test/Library/Application Support/TailRemote/ViewerProfiles/com.google.chrome")
        let args = ViewerBrowserLauncher.launchArguments(for: testURL, profileDirectory: profileDir)
        XCTAssertEqual(args, [
            "--user-data-dir=/Users/test/Library/Application Support/TailRemote/ViewerProfiles/com.google.chrome",
            "--disable-extensions",
            "--no-first-run",
            "--no-default-browser-check",
            "--use-mock-keychain",
            "--app=https://peer.tailnet.ts.net:7443"
        ])
    }

    func testParseProcArgs2HandlesSpacesPaddingAndIgnoresEnvp() {
        let profilePath = "/Users/test/Library/Application Support/TailRemote/ViewerProfiles/com.google.chrome"
        let data = makeProcArgs2(
            execPath: "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
            argv: [
                "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
                "--user-data-dir=\(profilePath)",
                "--disable-extensions"
            ],
            envp: ["--user-data-dir=/tmp/wrong", "HOME=/Users/test"]
        )
        let parsed = ViewerBrowserLauncher.parseProcArgs2(data)
        XCTAssertEqual(parsed?.count, 3)
        XCTAssertEqual(ViewerBrowserLauncher.extractUserDataDir(from: parsed ?? []), profilePath)

        let splitArgs = ["Chrome", "--user-data-dir", profilePath, "--app=https://example.com"]
        XCTAssertEqual(ViewerBrowserLauncher.extractUserDataDir(from: splitArgs), profilePath)
    }

    func testParseSingletonLockHandlesHyphenatedHostnames() {
        let parsed = ViewerBrowserLauncher.parseSingletonLock(target: "MacBook-Pro.local-4242")
        XCTAssertEqual(parsed?.host, "MacBook-Pro.local")
        XCTAssertEqual(parsed?.pid, 4242)
        XCTAssertNil(ViewerBrowserLauncher.parseSingletonLock(target: "MacBook-Pro.local-notapid"))
        XCTAssertNil(ViewerBrowserLauncher.parseSingletonLock(target: "nohyphen"))
        XCTAssertNil(ViewerBrowserLauncher.parseSingletonLock(target: "-4242"))
        XCTAssertNil(ViewerBrowserLauncher.parseSingletonLock(target: "host-0"))
    }

    // MARK: - Launch, Concurrency & Window Reuse Routing

    @MainActor
    func testUserChromeRunningNeverReusedLaunchesNewIsolatedInstance() async throws {
        let base = try makeTempDir()
        let chromeURL = appURL("Google Chrome")
        let now = Date()
        let userChrome = ViewerBrowserLauncher.RunningAppRef(pid: 1001, bundleID: "com.google.Chrome", isTerminated: false, launchDate: now)
        let ownedChrome = ViewerBrowserLauncher.RunningAppRef(pid: 2002, bundleID: "com.google.Chrome", isTerminated: false, launchDate: now)

        var focusedPIDs: [[pid_t]] = []
        var openedArgs: [[String]] = []
        var handoffCount = 0

        let launcher = ViewerBrowserLauncher(environment: .init(
            applicationSupportURL: { base },
            resolveTarget: { _ in .init(appURL: chromeURL, bundleID: "com.google.Chrome") },
            executableURL: { _ in chromeURL.appendingPathComponent("Contents/MacOS/Google Chrome") },
            runningApps: { $0.lowercased() == "com.google.chrome" ? [userChrome] : [] },
            processArguments: { pid in
                pid == 1001 ? ["/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"] : nil
            },
            localHostName: { self.testHost },
            focusWindow: { pids, _, _ in
                focusedPIDs.append(pids)
                return true
            },
            openNewInstance: { _, args in
                openedArgs.append(args)
                return ownedChrome
            },
            launchHandoff: { _, _ in
                handoffCount += 1
                return true
            },
            activateApp: { _ in },
            openDefaultBrowser: { _ in false }
        ))

        let result = await launcher.open(testURL, peerName: "WinHost")
        XCTAssertTrue(result.opened)
        XCTAssertFalse(result.focusedExisting)
        XCTAssertTrue(focusedPIDs.isEmpty, "Must never attempt to focus user's normal Chrome")
        XCTAssertEqual(handoffCount, 0)
        XCTAssertEqual(openedArgs.count, 1)
        XCTAssertTrue(openedArgs[0].contains("--disable-extensions"))
        XCTAssertTrue(openedArgs[0].contains("--app=\(testURL.absoluteString)"))
        XCTAssertTrue(openedArgs[0].contains { $0.hasPrefix("--user-data-dir=") && $0.hasSuffix("/com.google.chrome") })
    }

    @MainActor
    func testConcurrentOpensSerializeWithoutStallingAndSecondHandsOff() async throws {
        let base = try makeTempDir()
        let chromeURL = appURL("Google Chrome")
        let launchTime = Date()
        var running: [ViewerBrowserLauncher.RunningAppRef] = []
        var openNewCount = 0
        var handoffArgs: [[String]] = []
        var launchContinuation: CheckedContinuation<ViewerBrowserLauncher.RunningAppRef?, Never>?

        let launcher = ViewerBrowserLauncher(environment: .init(
            applicationSupportURL: { base },
            resolveTarget: { _ in .init(appURL: chromeURL, bundleID: "com.google.Chrome") },
            executableURL: { _ in chromeURL.appendingPathComponent("Contents/MacOS/Google Chrome") },
            runningApps: { _ in running },
            processArguments: { _ in nil },
            localHostName: { self.testHost },
            focusWindow: { _, _, _ in false },
            openNewInstance: { _, _ in
                openNewCount += 1
                return await withCheckedContinuation { cont in
                    launchContinuation = cont
                }
            },
            launchHandoff: { _, args in
                handoffArgs.append(args)
                return true
            },
            activateApp: { _ in },
            openDefaultBrowser: { _ in false }
        ))

        let first = Task { await launcher.open(self.testURL, peerName: "PeerA") }
        // Yield until first launch is suspended inside openNewInstance.
        while launchContinuation == nil {
            await Task.yield()
        }
        let second = Task { await launcher.open(self.secondURL, peerName: "PeerB") }
        await Task.yield()
        XCTAssertEqual(openNewCount, 1, "Second open must wait for first cold launch")

        let owned = ViewerBrowserLauncher.RunningAppRef(pid: 2002, bundleID: "com.google.Chrome", isTerminated: false, launchDate: launchTime)
        running = [owned]
        launchContinuation?.resume(returning: owned)

        let r1 = await first.value
        let r2 = await second.value
        XCTAssertTrue(r1.opened && !r1.focusedExisting)
        XCTAssertTrue(r2.opened && !r2.focusedExisting)
        XCTAssertEqual(openNewCount, 1)
        XCTAssertEqual(handoffArgs.count, 1)
        XCTAssertTrue(handoffArgs[0].contains("--app=\(secondURL.absoluteString)"))
    }

    @MainActor
    func testOwnedRunningFocusesExistingPeerOrHandsOffSecondPeer() async throws {
        let base = try makeTempDir()
        let profileDir = try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base)
        let chromeURL = appURL("Google Chrome")
        let now = Date()
        let userChrome = ViewerBrowserLauncher.RunningAppRef(pid: 1001, bundleID: "com.google.Chrome", isTerminated: false, launchDate: now)
        let ownedChrome = ViewerBrowserLauncher.RunningAppRef(pid: 2002, bundleID: "com.google.Chrome", isTerminated: false, launchDate: now)

        var focusedCalls: [([pid_t], String)] = []
        var openNewCount = 0
        var handoffArgs: [[String]] = []
        var activatedPIDs: [pid_t] = []

        let launcher = ViewerBrowserLauncher(environment: .init(
            applicationSupportURL: { base },
            resolveTarget: { _ in .init(appURL: chromeURL, bundleID: "com.google.Chrome") },
            executableURL: { _ in chromeURL.appendingPathComponent("Contents/MacOS/Google Chrome") },
            runningApps: { $0.lowercased() == "com.google.chrome" ? [userChrome, ownedChrome] : [] },
            processArguments: { pid in
                if pid == 1001 { return ["Chrome"] }
                if pid == 2002 { return ["Chrome", "--user-data-dir=\(profileDir.path)"] }
                return nil
            },
            localHostName: { self.testHost },
            focusWindow: { pids, peerName, _ in
                focusedCalls.append((pids, peerName))
                return peerName == "PeerA"
            },
            openNewInstance: { _, _ in
                openNewCount += 1
                return ownedChrome
            },
            launchHandoff: { _, args in
                handoffArgs.append(args)
                return true
            },
            activateApp: { activatedPIDs.append($0) },
            openDefaultBrowser: { _ in false }
        ))

        let r1 = await launcher.open(testURL, peerName: "PeerA")
        XCTAssertEqual(r1.opened, true)
        XCTAssertEqual(r1.focusedExisting, true)
        XCTAssertEqual(focusedCalls.last?.0, [2002])
        XCTAssertEqual(openNewCount, 0)
        XCTAssertTrue(handoffArgs.isEmpty)

        let r2 = await launcher.open(secondURL, peerName: "PeerB")
        XCTAssertEqual(r2.opened, true)
        XCTAssertEqual(r2.focusedExisting, false)
        XCTAssertEqual(openNewCount, 0)
        XCTAssertEqual(handoffArgs.count, 1)
        XCTAssertEqual(handoffArgs[0], ViewerBrowserLauncher.launchArguments(for: secondURL, profileDirectory: profileDir))
        XCTAssertEqual(activatedPIDs, [2002])
    }

    @MainActor
    func testPIDReuseAndStaleSingletonLockAreRejectedWhenProcArgsUnreadable() async throws {
        let base = try makeTempDir()
        let profileDir = try ViewerBrowserLauncher.prepareProfileDirectory(for: "com.google.Chrome", baseDirectory: base)
        let lockURL = profileDir.appendingPathComponent("SingletonLock")
        let sockURL = profileDir.appendingPathComponent("SingletonSocket")
        try FileManager.default.createSymbolicLink(atPath: lockURL.path, withDestinationPath: "\(testHost)-3003")
        try FileManager.default.createSymbolicLink(atPath: sockURL.path, withDestinationPath: "/tmp/sock")

        let chromeURL = appURL("Google Chrome")
        let t0 = Date()
        var running: [ViewerBrowserLauncher.RunningAppRef] = []
        var openNewCount = 0
        var focusedPIDs: [[pid_t]] = []

        let launcher = ViewerBrowserLauncher(environment: .init(
            applicationSupportURL: { base },
            resolveTarget: { _ in .init(appURL: chromeURL, bundleID: "com.google.Chrome") },
            executableURL: { _ in chromeURL.appendingPathComponent("Contents/MacOS/Google Chrome") },
            runningApps: { _ in running },
            processArguments: { _ in nil },
            localHostName: { self.testHost },
            focusWindow: { pids, _, _ in
                focusedPIDs.append(pids)
                return true
            },
            openNewInstance: { _, _ in
                openNewCount += 1
                return .init(pid: 3003, bundleID: "com.google.Chrome", isTerminated: false, launchDate: t0)
            },
            launchHandoff: { _, _ in false },
            activateApp: { _ in },
            openDefaultBrowser: { _ in false }
        ))

        // Valid live SingletonLock created right after launchDate -> reuses PID 3003.
        running = [.init(pid: 3003, bundleID: "com.google.Chrome", isTerminated: false, launchDate: t0.addingTimeInterval(-1))]
        let r1 = await launcher.open(testURL, peerName: "PeerA")
        XCTAssertTrue(r1.focusedExisting)
        XCTAssertEqual(focusedPIDs, [[3003]])

        // Owned browser exits and user's normal browser reuses PID 3003 within 1 second -> must NOT reuse.
        running = [.init(pid: 3003, bundleID: "com.google.Chrome", isTerminated: false, launchDate: t0.addingTimeInterval(1))]
        let r2 = await launcher.open(testURL, peerName: "PeerA")
        XCTAssertTrue(r2.opened && !r2.focusedExisting)
        XCTAssertEqual(openNewCount, 1)

        // Wrong hostname in SingletonLock -> must NOT reuse.
        try FileManager.default.removeItem(at: lockURL)
        try FileManager.default.createSymbolicLink(atPath: lockURL.path, withDestinationPath: "Other-Mac.local-3003")
        running = [.init(pid: 3003, bundleID: "com.google.Chrome", isTerminated: false, launchDate: t0.addingTimeInterval(-1))]
        let r3 = await launcher.open(testURL, peerName: "PeerA")
        XCTAssertTrue(r3.opened && !r3.focusedExisting)
        XCTAssertEqual(openNewCount, 2)
    }

    @MainActor
    func testNoChromiumFallsBackToSafariAndProfileErrorFallsBackSafely() async throws {
        let base = try makeTempDir()
        let decoy = try makeTempDir()
        let safari = ViewerBrowserLauncher.RunningAppRef(pid: 5005, bundleID: "com.apple.Safari", isTerminated: false, launchDate: Date())
        var safariFocused = false
        var openedDefault = false

        let safariLauncher = ViewerBrowserLauncher(environment: .init(
            applicationSupportURL: { base },
            resolveTarget: { _ in nil },
            executableURL: { _ in nil },
            runningApps: { $0 == "com.apple.Safari" ? [safari] : [] },
            processArguments: { _ in nil },
            localHostName: { self.testHost },
            focusWindow: { pids, _, _ in
                safariFocused = (pids == [5005])
                return safariFocused
            },
            openNewInstance: { _, _ in nil },
            launchHandoff: { _, _ in false },
            activateApp: { _ in },
            openDefaultBrowser: { _ in
                openedDefault = true
                return true
            }
        ))
        let r1 = await safariLauncher.open(testURL, peerName: "PeerA")
        XCTAssertTrue(r1.opened && r1.focusedExisting && safariFocused)
        XCTAssertFalse(openedDefault)

        try FileManager.default.createSymbolicLink(at: base.appendingPathComponent("TailRemote"), withDestinationURL: decoy)
        var chromiumAttempted = false
        let badProfileLauncher = ViewerBrowserLauncher(environment: .init(
            applicationSupportURL: { base },
            resolveTarget: { _ in .init(appURL: self.appURL("Google Chrome"), bundleID: "com.google.Chrome") },
            executableURL: { _ in self.appURL("Google Chrome").appendingPathComponent("Contents/MacOS/Google Chrome") },
            runningApps: { _ in [] },
            processArguments: { _ in nil },
            localHostName: { self.testHost },
            focusWindow: { _, _, _ in false },
            openNewInstance: { _, _ in
                chromiumAttempted = true
                return nil
            },
            launchHandoff: { _, _ in
                chromiumAttempted = true
                return false
            },
            activateApp: { _ in },
            openDefaultBrowser: { _ in
                openedDefault = true
                return true
            }
        ))
        let r2 = await badProfileLauncher.open(testURL, peerName: "PeerA")
        XCTAssertTrue(r2.opened && !r2.focusedExisting && openedDefault)
        XCTAssertFalse(chromiumAttempted)
    }
}
