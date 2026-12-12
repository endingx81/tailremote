import Foundation
import XCTest
@testable import TailRemote

final class DropTargetTests: XCTestCase {
    @MainActor
    func testValidateFolderDestinationRequiresLiveProbeAndRejectsUnprobedHomeTraversalAndSymlinks() throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent("tailremote-drop-test-\(UUID().uuidString)", isDirectory: true)
        defer { try? fm.removeItem(at: root) }

        let projectsDir = root.appendingPathComponent("Projects", isDirectory: true)
        let unprobedDir = root.appendingPathComponent("Unprobed", isDirectory: true)
        let symlinkDir = root.appendingPathComponent("link-to-projects", isDirectory: true)

        try fm.createDirectory(at: projectsDir, withIntermediateDirectories: true)
        try fm.createDirectory(at: unprobedDir, withIntermediateDirectories: true)
        try fm.createSymbolicLink(at: symlinkDir, withDestinationURL: projectsDir)

        let transfer = PlatformTransfer()

        // 1. Unprobed directory (even inside real $HOME like NSHomeDirectory()) must be REJECTED.
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(NSHomeDirectory(), percentDecode: false)
        ) { err in
            XCTAssertEqual((err as? PlatformError)?.status, 403)
        }
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(projectsDir.path, percentDecode: false)
        ) { err in
            XCTAssertEqual((err as? PlatformError)?.status, 403)
        }
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(unprobedDir.path, percentDecode: false)
        )

        // 2. Registering the probed folder permits ONLY that canonical directory.
        XCTAssertNotNil(transfer.registerProbedFolder(projectsDir.path))
        let resolvedProbed = try transfer.validateFolderDestination(projectsDir.path, percentDecode: false)
        XCTAssertEqual(resolvedProbed.path, projectsDir.resolvingSymlinksInPath().standardizedFileURL.path)

        // Sibling unprobed directory remains rejected.
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(unprobedDir.path, percentDecode: false)
        )

        // 3. Rejects .. traversal, relative paths, symlinks (even to a probed target), and missing paths.
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(root.path + "/Projects/../Projects", percentDecode: false)
        )
        XCTAssertThrowsError(
            try transfer.validateFolderDestination("relative/path", percentDecode: false)
        )
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(symlinkDir.path, percentDecode: false)
        )
        XCTAssertThrowsError(
            try transfer.validateFolderDestination(root.path + "/does-not-exist", percentDecode: false)
        )
    }

    @MainActor
    func testCreateUploadFileToProbedFolderWritesIntoExactDirectory() throws {
        let fm = FileManager.default
        let targetDir = fm.temporaryDirectory.appendingPathComponent("tailremote-folder-upload-\(UUID().uuidString)", isDirectory: true)
        defer { try? fm.removeItem(at: targetDir) }
        try fm.createDirectory(at: targetDir, withIntermediateDirectories: true)

        let transfer = PlatformTransfer()
        let encodedPath = targetDir.path.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed)!

        // Missing destinationPath for destination=folder must fail with 400.
        XCTAssertThrowsError(
            try transfer.createUploadFile(filename: "note.txt", destination: "folder", destinationPath: nil)
        )

        // Register probed folder and upload into it.
        XCTAssertNotNil(transfer.registerProbedFolder(targetDir.path))
        let (fileURL, handle, relPath) = try transfer.createUploadFile(
            filename: "report.pdf",
            destination: "folder",
            destinationPath: encodedPath
        )
        try handle?.write(contentsOf: Data("hello".utf8))
        try handle?.close()
        XCTAssertEqual(fileURL.deletingLastPathComponent().resolvingSymlinksInPath().path, targetDir.resolvingSymlinksInPath().path)
        XCTAssertEqual(relPath, "report.pdf")
        XCTAssertEqual(try Data(contentsOf: fileURL), Data("hello".utf8))
    }

    @MainActor
    func testDropTargetEndpointValidatesCoordsAndReturnsPayload() async throws {
        let host = HostController()

        // Missing query params -> 400.
        let badGet = HostRequest(
            method: "GET",
            path: "/api/drop-target",
            body: Data(),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581",
            query: ["x": "0.5"]
        )
        let badGetResp = await host.handle(badGet)
        XCTAssertEqual(badGetResp.status, 400)

        // NaN coordinate -> 400.
        let nanGet = HostRequest(
            method: "GET",
            path: "/api/drop-target",
            body: Data(),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581",
            query: ["x": "nan", "y": "0.5"]
        )
        let nanGetResp = await host.handle(nanGet)
        XCTAssertEqual(nanGetResp.status, 400)

        // Valid GET -> 200 with kind, label, pasteShortcut.
        let okGet = HostRequest(
            method: "GET",
            path: "/api/drop-target",
            body: Data(),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581",
            query: ["x": "0.5", "y": "0.5"]
        )
        let okGetResp = await host.handle(okGet)
        XCTAssertEqual(okGetResp.status, 200)
        let json = try XCTUnwrap(try JSONSerialization.jsonObject(with: okGetResp.body) as? [String: Any])
        let kind = try XCTUnwrap(json["kind"] as? String)
        XCTAssertTrue(["folder", "desktop", "app", "downloads"].contains(kind), "Unexpected kind: \(kind)")
        XCTAssertNotNil(json["label"] as? String)
        XCTAssertEqual(json["pasteShortcut"] as? String, "⌘V")

        // Valid POST -> 200.
        let okPost = HostRequest(
            method: "POST",
            path: "/api/drop-target",
            body: Data("{\"x\":0.25,\"y\":0.75}".utf8),
            local: true,
            direct: false,
            directToken: nil,
            clientIP: nil,
            hostHeader: "127.0.0.1:17581"
        )
        let okPostResp = await host.handle(okPost)
        XCTAssertEqual(okPostResp.status, 200)
    }

    func testParseRFC3339AndRelativeTime() async {
        XCTAssertNil(PeerDiscovery.parseRFC3339(nil))
        XCTAssertNil(PeerDiscovery.parseRFC3339(""))
        XCTAssertNil(PeerDiscovery.parseRFC3339("0001-01-01T00:00:00Z"))
        XCTAssertNil(PeerDiscovery.parseRFC3339("not-a-timestamp"))

        let d1 = PeerDiscovery.parseRFC3339("2026-04-10T14:23:45Z")
        let d2 = PeerDiscovery.parseRFC3339("2026-04-10T14:23:45.123456Z")
        let d3 = PeerDiscovery.parseRFC3339("2026-04-10T16:23:45+02:00")
        XCTAssertNotNil(d1)
        XCTAssertEqual(d1, d2)
        XCTAssertEqual(d1, d3)

        await MainActor.run {
            let lang = AppLanguage.shared
            let saved = lang.overrideCode
            defer { lang.overrideCode = saved }
            let now = Date(timeIntervalSince1970: 1_775_831_025)

            lang.overrideCode = "en"
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-30), now: now), "just now")
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-300), now: now), "5m ago")
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-7200), now: now), "2h ago")
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-172_800), now: now), "2d ago")

            lang.overrideCode = "zh-Hans"
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-7200), now: now), "2 小时前")

            lang.overrideCode = "ja"
            XCTAssertEqual(lang.relativeTime(from: now.addingTimeInterval(-7200), now: now), "2時間前")
        }
    }

    func testCompatibleDisplayModesFilteringAndDedup() {
        let current = PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 3840, pixelHeight: 2160, refreshRate: 120)
        let candidates: [(mode: PlatformDisplayMode, usable: Bool)] = [
            // Duplicate of current at another rate
            (PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 3840, pixelHeight: 2160, refreshRate: 60), true),
            // Compatible 1x mode at 60 Hz
            (PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 1920, pixelHeight: 1080, refreshRate: 60), true),
            // Duplicate 1x mode at 120 Hz
            (PlatformDisplayMode(width: 1920, height: 1080, pixelWidth: 1920, pixelHeight: 1080, refreshRate: 120), true),
            // Incompatible 30 Hz mode (below 60 Hz floor)
            (PlatformDisplayMode(width: 2560, height: 1440, pixelWidth: 5120, pixelHeight: 2880, refreshRate: 30), true),
            // Unusable for desktop GUI
            (PlatformDisplayMode(width: 1280, height: 720, pixelWidth: 1280, pixelHeight: 720, refreshRate: 60), false),
            // Non-1x/2x fractional scale
            (PlatformDisplayMode(width: 1000, height: 500, pixelWidth: 1500, pixelHeight: 750, refreshRate: 60), true),
            // Compatible 2x mode at 60 Hz
            (PlatformDisplayMode(width: 1440, height: 900, pixelWidth: 2880, pixelHeight: 1800, refreshRate: 60), true),
        ]

        let modes = PlatformDisplayMode.compatibleModes(current: current, candidates: candidates, swap: false)
        XCTAssertEqual(modes, [
            [1920, 1080, 2],
            [1920, 1080, 1],
            [1440, 900, 2],
        ])

        let swapped = PlatformDisplayMode.compatibleModes(current: current, candidates: candidates, swap: true)
        XCTAssertEqual(swapped, [
            [1080, 1920, 2],
            [1080, 1920, 1],
            [900, 1440, 2],
        ])

        // 0 Hz (unspecified) matches 0 Hz and >= 60 Hz, rejects 30 Hz
        XCTAssertTrue(PlatformDisplayMode.isRefreshRateCompatible(0, with: 0))
        XCTAssertTrue(PlatformDisplayMode.isRefreshRateCompatible(60, with: 0))
        XCTAssertFalse(PlatformDisplayMode.isRefreshRateCompatible(30, with: 0))
    }
}
