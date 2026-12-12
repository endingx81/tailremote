import Foundation
import XCTest
@testable import TailRemote

final class ViewerBrowserSelectionTests: XCTestCase {
    private let viewerURL = URL(string: "https://peer.tailnet.ts.net:7443")!
    private let chromeURL = URL(fileURLWithPath: "/Applications/Google Chrome.app")
    private let chromeBetaURL = URL(fileURLWithPath: "/Applications/Google Chrome Beta.app")
    private let edgeURL = URL(fileURLWithPath: "/Applications/Microsoft Edge.app")
    private let safariURL = URL(fileURLWithPath: "/Applications/Safari.app")
    private let firefoxURL = URL(fileURLWithPath: "/Applications/Firefox.app")

    private func bundleID(for appURL: URL) -> String? {
        switch appURL {
        case chromeURL: return "com.google.Chrome"
        case chromeBetaURL: return "com.google.Chrome.beta"
        case edgeURL: return "com.microsoft.edgemac"
        case safariURL: return "com.apple.Safari"
        case firefoxURL: return "org.mozilla.firefox"
        default: return nil
        }
    }

    func testPrioritizesChromeOverSafariDefault() {
        let target = AppDelegate.resolveViewerAppModeTarget(
            for: viewerURL,
            appURLForBundleID: { $0 == "com.google.Chrome" ? self.chromeURL : nil },
            defaultAppURL: { _ in self.safariURL },
            bundleIDForAppURL: bundleID(for:)
        )
        XCTAssertEqual(target?.appURL, chromeURL)
        XCTAssertEqual(target?.bundleID, "com.google.Chrome")
    }

    func testPrioritizesChromeOverEdgeDefault() {
        let target = AppDelegate.resolveViewerAppModeTarget(
            for: viewerURL,
            appURLForBundleID: { $0 == "com.google.Chrome" ? self.chromeURL : nil },
            defaultAppURL: { _ in self.edgeURL },
            bundleIDForAppURL: bundleID(for:)
        )
        XCTAssertEqual(target?.appURL, chromeURL)
        XCTAssertEqual(target?.bundleID, "com.google.Chrome")
    }

    func testKeepsChromeBetaWhenItIsSystemDefault() {
        let target = AppDelegate.resolveViewerAppModeTarget(
            for: viewerURL,
            appURLForBundleID: {
                if $0 == "com.google.Chrome" { return self.chromeURL }
                if $0 == "com.google.Chrome.beta" { return self.chromeBetaURL }
                return nil
            },
            defaultAppURL: { _ in self.chromeBetaURL },
            bundleIDForAppURL: bundleID(for:)
        )
        XCTAssertEqual(target?.appURL, chromeBetaURL)
        XCTAssertEqual(target?.bundleID, "com.google.Chrome.beta")
    }

    func testFallsBackToDefaultChromiumWhenChromeNotInstalled() {
        let target = AppDelegate.resolveViewerAppModeTarget(
            for: viewerURL,
            appURLForBundleID: { _ in nil },
            defaultAppURL: { _ in self.edgeURL },
            bundleIDForAppURL: bundleID(for:)
        )
        XCTAssertEqual(target?.appURL, edgeURL)
        XCTAssertEqual(target?.bundleID, "com.microsoft.edgemac")
    }

    func testReturnsNilWhenChromeNotInstalledAndDefaultIsNonChromium() {
        let target = AppDelegate.resolveViewerAppModeTarget(
            for: viewerURL,
            appURLForBundleID: { _ in nil },
            defaultAppURL: { _ in self.firefoxURL },
            bundleIDForAppURL: bundleID(for:)
        )
        XCTAssertNil(target)
    }
}
