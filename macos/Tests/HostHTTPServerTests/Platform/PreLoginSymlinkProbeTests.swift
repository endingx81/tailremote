import Darwin
import Foundation
import Security
import XCTest
@testable import CokacRemote

/// Probes for an open question about the login window copy, not part of the ordinary
/// test run: they are skipped unless `COKACREMOTE_SECURITY_PROBE=1` is set, which
/// `scripts/verify-root-daemon.sh symlink-probe` does.
///
/// The question: the daemon copies the installed app into a folder only root can enter,
/// checks the copy's signature, and has launchd run that copy as root. If the installed
/// app's path is a symbolic link, is the link what gets copied and run? Then the program
/// launchd starts as root would still live wherever the link points, in a place that can
/// be changed after the check.
///
/// A probe that FAILS means the weakness is real on this macOS.
final class PreLoginSymlinkProbeTests: XCTestCase {
    private var root: URL!

    override func setUpWithError() throws {
        try XCTSkipUnless(
            ProcessInfo.processInfo.environment["COKACREMOTE_SECURITY_PROBE"] == "1",
            "security probe; run scripts/verify-root-daemon.sh symlink-probe"
        )
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("CokacRemote-symlink-probe-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    }

    override func tearDown() {
        if let root { try? FileManager.default.removeItem(at: root) }
    }

    private func isSymbolicLink(_ url: URL) -> Bool {
        var info = stat()
        return lstat(url.path, &info) == 0 && (info.st_mode & S_IFMT) == S_IFLNK
    }

    /// Step 1: what `installAgent` leaves in the root-only folder when the app it is given
    /// is reached through a symbolic link.
    func testProbeInstalledCopyIsNotASymbolicLink() throws {
        let manager = FileManager.default
        let real = root.appendingPathComponent("elsewhere/CokacRemote.app")
        let program = real.appendingPathComponent(PreLoginAccess.executableRelativePath)
        try manager.createDirectory(at: program.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("#!/bin/sh\n".utf8).write(to: program)
        let link = root.appendingPathComponent("Applications/CokacRemote.app")
        try manager.createDirectory(at: link.deletingLastPathComponent(), withIntermediateDirectories: true)
        try manager.createSymbolicLink(at: link, withDestinationURL: real)

        let paths = PreLoginAccess.Paths(
            agentPlist: root.appendingPathComponent("LaunchAgents/agent.plist"),
            state: root.appendingPathComponent("state/prelogin.json"),
            appCopy: root.appendingPathComponent("state/PreLogin.noindex/CokacRemote.app"),
            accessLog: root.appendingPathComponent("logs/prelogin-access.log")
        )
        // The signature check is stood in for by one that, like the real one, follows links.
        let source = PreLoginAccess.Source(
            bundle: link,
            isGenuine: { manager.fileExists(atPath: $0.appendingPathComponent(PreLoginAccess.executableRelativePath).path) },
            identity: { _ in Data("probe".utf8) },
            provesAdministrator: { _ in true }
        )
        do {
            try PreLoginAccess.installAgent(source: source, paths: paths)
        } catch {
            // Refusing a linked app outright is a safe outcome.
            print("PROBE installAgent refused the linked app: \(error.localizedDescription)")
            return
        }
        let linked = isSymbolicLink(paths.appCopy)
        print("PROBE installed copy is a symbolic link: \(linked)")
        XCTAssertFalse(linked, """
            VULNERABLE: the root-only folder holds a link to \(real.path), not a copy. \
            launchd would run the program from there as root.
            """)
    }

    /// Step 2, for information: whether macOS's signature check, with the flags the daemon
    /// uses, accepts a symbolic link to a signed app. Calculator stands in for the app.
    func testProbeSignatureCheckOnALinkToASignedApp() throws {
        let target = URL(fileURLWithPath: "/System/Applications/Calculator.app")
        try XCTSkipUnless(FileManager.default.fileExists(atPath: target.path), "Calculator.app not found")
        let link = root.appendingPathComponent("Linked.app")
        try FileManager.default.createSymbolicLink(at: link, withDestinationURL: target)

        var requirement: SecRequirement?
        XCTAssertEqual(SecRequirementCreateWithString("anchor apple" as CFString, [], &requirement), errSecSuccess)
        var code: SecStaticCode?
        let created = SecStaticCodeCreateWithPath(link as CFURL, [], &code)
        guard created == errSecSuccess, let code, let requirement else {
            print("PROBE signature check could not open the link (status \(created)): a link is not accepted")
            return
        }
        let flags = SecCSFlags(rawValue: kSecCSStrictValidate | kSecCSCheckAllArchitectures | kSecCSCheckNestedCode)
        let status = SecStaticCodeCheckValidity(code, flags, requirement)
        print("PROBE signature check on a link to a signed app: status \(status)")
        // Not a failure in itself: it shows that the signature check cannot be what keeps
        // a link out of the root-only folder, which is why `installAgent` checks for one.
        if status == errSecSuccess {
            print("PROBE note: macOS accepts a link to a signed app, so only installAgent's own check stops one")
        }
    }
}
