import XCTest
@testable import TailRemote

final class PeerDisplayNameTests: XCTestCase {
    func testSanitizeTailscaleHostnameMatchesUpstreamRules() {
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname(""), "")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname(" "), "")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("OBERON"), "oberon")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("Lewis's MacBook Pro"), "lewiss-macbook-pro")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("Lewis\u{2019}s MacBook Pro"), "lewiss-macbook-pro")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("Avery's iPhone 4(SE)"), "averys-iphone-4se")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("mon.ipn.dev"), "mon-ipn-dev")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("admin@example.com"), "admin-example-com")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname(".bound.ary."), "bound-ary")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("-a-"), "a")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("computer.local"), "computer")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("computer.localdomain"), "computer")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("computer.lan"), "computer")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("测试电脑"), "")
        XCTAssertEqual(PeerDiscovery.sanitizeTailscaleHostname("Lewis的MacBook"), "lewismacbook")
        XCTAssertEqual(
            PeerDiscovery.sanitizeTailscaleHostname(String(repeating: "test.", count: 20)),
            "test-test-test-test-test-test-test-test-test-test-test-test-tes"
        )
    }

    func testResolvePeerDisplayNameKeepsUnmodifiedAndDuplicateSuffixHostnames() {
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "HotPixel-Alpha", dnsName: "hotpixel-alpha.tailnet.ts.net."),
            "HotPixel-Alpha"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "Lewis's MacBook Pro", dnsName: "lewiss-macbook-pro.tailnet.ts.net."),
            "Lewis's MacBook Pro"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "Lewis\u{2019}s MacBook Pro", dnsName: "lewiss-macbook-pro.tailnet.ts.net."),
            "Lewis\u{2019}s MacBook Pro"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "Lewis's MacBook Pro", dnsName: "lewiss-macbook-pro-1.tailnet.ts.net."),
            "Lewis's MacBook Pro"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "Lewis's MacBook Pro", dnsName: "lewiss-macbook-pro-2.tailnet.ts.net."),
            "Lewis's MacBook Pro"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "mac-mini.local", dnsName: "mac-mini.tailnet.ts.net."),
            "mac-mini.local"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(
                hostName: "Lewis's Studio",
                dnsName: "mac-studio.tailnet.ts.net.",
                tailscaleHostName: "Mac-Studio"
            ),
            "Lewis's Studio"
        )
    }

    func testResolvePeerDisplayNameUsesTailscaleLabelWhenRenamedOrUnusable() {
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "DESKTOP-9F8A7B", dnsName: "work-pc.tailnet.ts.net."),
            "work-pc"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "Lewis's MacBook Pro", dnsName: "studio-mac.tailnet.ts.net."),
            "studio-mac"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "server", dnsName: "server-prod.tailnet.ts.net."),
            "server-prod"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "server-1", dnsName: "server-2.tailnet.ts.net."),
            "server-2"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "测试电脑", dnsName: "my-mac.tailnet.ts.net."),
            "my-mac"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "Lewis的MacBook", dnsName: "lewismacbook.tailnet.ts.net."),
            "Lewis的MacBook"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "Lewis的MacBook", dnsName: "office-mac.tailnet.ts.net."),
            "office-mac"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "", dnsName: "work-mac.tailnet.ts.net."),
            "work-mac"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "   ", dnsName: "work-mac.tailnet.ts.net."),
            "work-mac"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "bad\nname", dnsName: "badname.tailnet.ts.net."),
            "badname"
        )
        XCTAssertEqual(
            PeerDiscovery.resolvePeerDisplayName(hostName: "MyPC", dnsName: ""),
            "MyPC"
        )
    }

    func testOfflinePeerCacheTransitionWhenTailscaleRenameRevertsToDefault() throws {
        let lan = [LANInterface(mac: "AA:BB:CC:DD:EE:FF", ip: "192.168.1.10", broadcast: "192.168.1.255", subnet: "192.168.1.0/24")]
        let cachedWithHost = CachedPeerWOL(
            id: "node-1",
            name: "work-mac",
            dns: "work-mac.tailnet.ts.net",
            hostName: "Lewis MacBook",
            deviceType: "laptop",
            mac: "AA:BB:CC:DD:EE:FF",
            ip: "192.168.1.10",
            broadcast: "192.168.1.255",
            subnet: "192.168.1.0/24",
            lan: lan
        )
        let revertedNode = try XCTUnwrap(TSAccess.Node(dictionary: [
            "ID": "node-1",
            "HostName": "MacBook",
            "DNSName": "macbook.tailnet.ts.net.",
            "OS": "macOS",
            "Online": false,
            "Active": false,
            "TailscaleIPs": ["100.64.0.2"],
        ]))
        let resolvedWithHost = try XCTUnwrap(PeerDiscovery.offlinePeer(node: revertedNode, cached: cachedWithHost, recent: [:]))
        XCTAssertEqual(resolvedWithHost.name, "Lewis MacBook")

        let legacyCachedNoHost = CachedPeerWOL(
            id: "node-1",
            name: "work-mac",
            dns: "work-mac.tailnet.ts.net",
            deviceType: "laptop",
            mac: "AA:BB:CC:DD:EE:FF",
            ip: "192.168.1.10",
            broadcast: "192.168.1.255",
            subnet: "192.168.1.0/24",
            lan: lan
        )
        let resolvedLegacy = try XCTUnwrap(PeerDiscovery.offlinePeer(node: revertedNode, cached: legacyCachedNoHost, recent: [:]))
        XCTAssertEqual(resolvedLegacy.name, "MacBook")

        let resolvedCachedEmptyRecent = try XCTUnwrap(
            PeerDiscovery.offlinePeer(node: revertedNode, cached: cachedWithHost, recent: ["node-1": ""])
        )
        XCTAssertEqual(resolvedCachedEmptyRecent.name, "Lewis MacBook")

        let resolvedRecentOnly = try XCTUnwrap(
            PeerDiscovery.offlinePeer(node: revertedNode, cached: nil, recent: ["node-1": ""])
        )
        XCTAssertEqual(resolvedRecentOnly.name, "MacBook")
    }
}
