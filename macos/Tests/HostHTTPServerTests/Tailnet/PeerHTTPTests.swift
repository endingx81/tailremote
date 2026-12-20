import Foundation
import XCTest
@testable import CokacRemote

/// What another device on the tailnet can do to the requests this host sends it.
final class PeerHTTPTests: XCTestCase {
    private final class Counter: @unchecked Sendable {
        private let lock = NSLock()
        private var count = 0
        func increment() { lock.withLock { count += 1 } }
        var value: Int { lock.withLock { count } }
    }

    private var server: TailHTTPServer!
    private var serverTask: Task<Void, Never>!
    private var base: URL!
    private let redirectTargetHits = Counter()

    override func setUp() async throws {
        let server = TailHTTPServer(host: "127.0.0.1", port: 0)
        let hits = redirectTargetHits
        serverTask = Task {
            try? await server.run { request in
                switch request.path {
                case "/redirect":
                    return HostResponse(status: 302, headers: ["location": "/target"])
                case "/target":
                    hits.increment()
                    return HostResponse(status: 200, type: "application/json", body: Data(#"{"service":"cokacremote"}"#.utf8))
                case "/big":
                    return HostResponse(status: 200, type: "application/octet-stream", body: Data(count: 200_000))
                case "/slow":
                    try? await Task.sleep(for: .seconds(3))
                    return HostResponse(status: 200, type: "application/json", body: Data("{}".utf8))
                default:
                    return HostResponse(status: 200, type: "application/json", body: Data(#"{"ok":true}"#.utf8))
                }
            }
        }
        try await server.waitUntilListening()
        let listening = await server.listeningPort
        let port = try XCTUnwrap(listening)
        base = URL(string: "http://127.0.0.1:\(port)")!
        self.server = server
    }

    override func tearDown() async throws {
        await server.stop()
        serverTask.cancel()
    }

    private func send(
        _ path: String, deadline: TimeInterval = 5, using http: PeerHTTP = PeerHTTP()
    ) async -> (data: Data?, response: URLResponse?, error: Error?) {
        let request = URLRequest(url: base.appendingPathComponent(path),
                                 cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 10)
        return await withCheckedContinuation { continuation in
            http.send(request, deadline: deadline) { data, response, error in
                continuation.resume(returning: (data, response, error))
            }
        }
    }

    func testAnOrdinaryReplyIsDelivered() async throws {
        let reply = await send("ok")
        XCTAssertNil(reply.error)
        XCTAssertEqual((reply.response as? HTTPURLResponse)?.statusCode, 200)
        let body = try XCTUnwrap(reply.data)
        XCTAssertEqual(try JSONObject.decode(body)["ok"] as? Bool, true)
    }

    func testARedirectIsHandedBackAndNotFollowed() async {
        let reply = await send("redirect")
        XCTAssertEqual((reply.response as? HTTPURLResponse)?.statusCode, 302)
        XCTAssertEqual(redirectTargetHits.value, 0, "the request was sent on to the redirect's target")
    }

    func testAReplyOverTheLimitIsRefused() async {
        let reply = await send("big")
        XCTAssertNil(reply.data)
        XCTAssertTrue(reply.error is PeerHTTP.ResponseTooLarge, "got \(String(describing: reply.error))")
    }

    func testTheLimitAlsoHoldsWhenTheReplyFitsTheDefault() async {
        let reply = await send("ok", using: PeerHTTP(maxResponseBytes: 4))
        XCTAssertNil(reply.data)
        XCTAssertTrue(reply.error is PeerHTTP.ResponseTooLarge, "got \(String(describing: reply.error))")
    }

    func testAnExchangeEndsAtItsDeadline() async {
        let started = Date()
        let reply = await send("slow", deadline: 0.5)
        XCTAssertNil(reply.data)
        XCTAssertTrue(reply.error is PeerHTTP.DeadlineExceeded, "got \(String(describing: reply.error))")
        XCTAssertLessThan(Date().timeIntervalSince(started), 2.5)
    }
}
