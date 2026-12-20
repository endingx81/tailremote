import Foundation
import XCTest
@testable import TailRemote

final class DirectBonjourTests: XCTestCase {
    func testTXTRecordContractContainsExactFieldsAndNoSecrets() {
        let txt = DirectNetworkAdvertiser.buildTXTRecord(
            name: "Studio Mac",
            host: "192.168.1.42",
            port: 7444,
            scheme: "http"
        )
        let decoded = txt.mapValues { String(decoding: $0, as: UTF8.self) }
        XCTAssertEqual(decoded["name"], "Studio Mac")
        XCTAssertEqual(decoded["os"], "macOS")
        XCTAssertEqual(decoded["host"], "192.168.1.42")
        XCTAssertEqual(decoded["port"], "7444")
        XCTAssertEqual(decoded["scheme"], "http")
        XCTAssertNil(decoded["token"])
        XCTAssertEqual(decoded.count, 5)
    }

    func testLiveBonjourPublishResolveAndStop() throws {
        let serviceName = "TailRemoteTest-\(ProcessInfo.processInfo.processIdentifier)"
        let advertiser = DirectNetworkAdvertiser()
        XCTAssertFalse(advertiser.isAdvertising)

        advertiser.start(name: serviceName, host: "192.168.1.42", port: 17444, scheme: "http")
        defer { advertiser.stop() }
        XCTAssertTrue(advertiser.isAdvertising)

        final class Resolver: NSObject, NetServiceDelegate {
            let exp: XCTestExpectation
            var txt: [String: String] = [:]
            var resolvedPort: Int = -1
            init(_ exp: XCTestExpectation) { self.exp = exp }
            func netServiceDidResolveAddress(_ sender: NetService) {
                resolvedPort = sender.port
                if let data = sender.txtRecordData() {
                    txt = NetService.dictionary(fromTXTRecord: data).mapValues {
                        String(decoding: $0, as: UTF8.self)
                    }
                }
                exp.fulfill()
            }
        }

        let exp = expectation(description: "bonjour resolve")
        let resolver = Resolver(exp)
        let probe = NetService(domain: "local.", type: "_tailremote._tcp.", name: serviceName)
        probe.delegate = resolver
        probe.schedule(in: .main, forMode: .common)
        probe.resolve(withTimeout: 5.0)

        wait(for: [exp], timeout: 6.0)
        probe.stop()
        probe.remove(from: .main, forMode: .common)

        XCTAssertEqual(resolver.resolvedPort, 17444)
        XCTAssertEqual(resolver.txt["name"], serviceName)
        XCTAssertEqual(resolver.txt["os"], "macOS")
        XCTAssertEqual(resolver.txt["host"], "192.168.1.42")
        XCTAssertEqual(resolver.txt["port"], "17444")
        XCTAssertEqual(resolver.txt["scheme"], "http")
        XCTAssertNil(resolver.txt["token"])

        advertiser.stop()
        XCTAssertFalse(advertiser.isAdvertising)
    }
}
