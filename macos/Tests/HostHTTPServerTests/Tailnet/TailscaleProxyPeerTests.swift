import XCTest
@testable import TailRemote

final class TailscaleProxyPeerTests: XCTestCase {
    func testParseNetstatEstablishedLoopbackPIDMatchesAndRejectsNonEstablished() {
        let sample = """
        Active Internet connections (including servers)
        Proto Recv-Q Send-Q  Local Address          Foreign Address        (state)          rxbytes      txbytes  rhiwat  shiwat          process:pid    state
        tcp4       0      0  127.0.0.1.17581        127.0.0.1.62008        ESTABLISHED      1823038       677675  367618  171564       TailRemote:14408  00102
        tcp4       0      0  127.0.0.1.62008        127.0.0.1.17581        ESTABLISHED      1490082       877927  296640  146988 io.tailscale.ipn:892    00182
        tcp4       0      0  127.0.0.1.62009        127.0.0.1.17581        FIN_WAIT_2             0            0  131072  131072 io.tailscale.ipn:892    00182
        tcp4       0      0  127.0.0.1.62010        127.0.0.1.17581        TIME_WAIT              0            0  131072  131072 io.tailscale.ipn:892    00182
        tcp4       0      0  192.168.3.4.62011      127.0.0.1.17581        ESTABLISHED            0            0  131072  131072 io.tailscale.ipn:892    00182
        tcp6       0      0  ::1.62012              ::1.17581              ESTABLISHED            0            0  131072  131072       tailscaled:901    00182
        tcp4       0      0  127.0.0.1.62013        127.0.0.1.17581        ESTABLISHED            0            0  131072  131072              902          00182
        tcp4       0      0  127.0.0.1.62014        127.0.0.1.17581        ESTABLISHED            0            0  131072  131072     bad:892 x:35722       00182
        tcp4       0      0  127.0.0.1.62015        127.0.0.1.17581        ESTABLISHED            0            0  131072  131072     bad:892 x :35723      00182
        """

        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62008, serverPort: 17581),
            892
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62012, serverPort: 17581),
            901
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62013, serverPort: 17581),
            902
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62014, serverPort: 17581),
            35722
        )
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62015, serverPort: 17581),
            35723
        )

        let fullMacOS27Sample = """
        Active Internet connections (including servers)
        Proto Recv-Q Send-Q  Local Address          Foreign Address        (state)          rxbytes      txbytes  rhiwat  shiwat          process:pid    state  options           gencnt    flags   flags1 usecnt rtncnt fltrs
        tcp4       0      0  127.0.0.1.62016        127.0.0.1.17581        ESTABLISHED          780           78  408000  146988       bad:892 x:35724  00102 00000104 000000000a104a43 00000081 01000800      2      0 000000
        """
        XCTAssertEqual(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(fullMacOS27Sample, clientPort: 62016, serverPort: 17581),
            35724
        )

        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62009, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62010, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62011, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID(sample, clientPort: 62099, serverPort: 17581)
        )
        XCTAssertNil(
            TailscaleProxyPeer.parseNetstatEstablishedLoopbackPID("", clientPort: 62008, serverPort: 17581)
        )
    }

    func testUnownedLoopbackSocketFailsClosed() {
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "127.0.0.1", clientPort: 65431, serverPort: 65432)
        )
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "192.168.1.20", clientPort: 62008, serverPort: 17581)
        )
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "127.0.0.1", clientPort: 0, serverPort: 17581)
        )
        XCTAssertFalse(
            TailscaleProxyPeer.isTrustedLoopbackProxy(clientIP: "127.0.0.1", clientPort: 62008, serverPort: 0)
        )
    }
}
