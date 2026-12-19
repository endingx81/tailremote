import Foundation
import XCTest
@testable import CokacRemote

final class HostHTTPServerServeAvailabilityTests: XCTestCase {
    private var root: URL!
    private var server: HostHTTPServer!
    private var task: Task<Void, Error>!
    private var port: UInt16 = 0
    private var accessLog: AccessLog!

    private let serveHost = "mac.tail12345.ts.net:7443"
    private var serveURL: URL { URL(string: "https://\(serveHost)")! }
    private var serveOrigin: String { serveURL.absoluteString }

    override func setUp() async throws {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("CokacRemote-serve-avail-\(UUID().uuidString)", isDirectory: true)
        let webRoot = root.appendingPathComponent("Web", isDirectory: true)
        try FileManager.default.createDirectory(at: webRoot, withIntermediateDirectories: true)
        try Data("<!doctype html><title>Serve Test</title>".utf8)
            .write(to: webRoot.appendingPathComponent("index.html"))

        let uploads = root.appendingPathComponent("uploads", isDirectory: true)
        try FileManager.default.createDirectory(at: uploads, withIntermediateDirectories: true)
        let transfer = await MainActor.run { PlatformTransfer() }
        accessLog = AccessLog(url: root.appendingPathComponent("access.log"))
        let log = accessLog

        server = HostHTTPServer(
            webRoot: webRoot,
            port: 0,
            handler: { request in
                try .json(["method": request.method, "path": request.path, "local": request.local])
            },
            createUpload: { name, destination, relPath, transferId, isDirectory, destinationPath in
                try await HTTPFileIO.run {
                    try transfer.createUploadFileWithLease(
                        filename: name,
                        destination: destination,
                        relativePath: relPath,
                        transferId: transferId,
                        isDirectory: isDirectory,
                        destinationPath: destinationPath,
                        baseDirectoryOverride: uploads
                    )
                }
            },
            downloadLookup: { _ in nil },
            tailscaleProxyVerifier: { _, _, _ in true },
            accessLog: log
        )
        let instance = server!
        task = Task { try await instance.run() }
        try await instance.waitUntilListening()
        let boundPort = await instance.listeningPort
        port = try XCTUnwrap(boundPort)
    }

    override func tearDown() async throws {
        await server?.stop()
        task?.cancel()
        _ = await task?.result
        if let root { try? FileManager.default.removeItem(at: root) }
    }

    private func send(
        _ path: String = "/",
        method: String = "GET",
        headers: [String: String] = [:],
        body: Data = Data()
    ) throws -> WireResponse {
        let client = try TCPClient(port: port)
        var fields = headers
        if !fields.keys.contains(where: { $0.lowercased() == "host" }) {
            fields["Host"] = "127.0.0.1:\(port)"
        }
        if !fields.keys.contains(where: { $0.lowercased() == "x-forwarded-for" }) &&
            !fields.keys.contains(where: { $0.lowercased() == "x-cokacremote-local" }) &&
            fields.first(where: { $0.key.lowercased() == "host" })?.value == "127.0.0.1:\(port)" {
            fields[LocalKeyStore.headerName] = server.localKey
        }
        if !fields.keys.contains(where: { $0.lowercased() == "content-length" }) {
            fields["Content-Length"] = String(body.count)
        }
        let head = "\(method) \(path) HTTP/1.1\r\n"
            + fields.map { "\($0.key): \($0.value)\r\n" }.joined()
            + "\r\n"
        try client.write(head)
        if !body.isEmpty { try client.write(body) }
        return try client.response(head: method == "HEAD")
    }

    private func serveHeaders(origin: String? = nil, extra: [String: String] = [:]) -> [String: String] {
        var headers = [
            "Host": serveHost,
            "X-Forwarded-For": "100.64.0.99"
        ]
        if let origin { headers["Origin"] = origin }
        for (k, v) in extra { headers[k] = v }
        return headers
    }

    /// Sets a remote password and signs in as the Serve test peer.
    private func signIn() async throws -> [String: String] {
        let password = "serve availability password"
        try await server.setPassword(try XCTUnwrap(RemotePassword.verifier(for: password)))
        let login = try send("/api/auth/password", method: "POST",
                             headers: serveHeaders(origin: serveOrigin), body: Data(password.utf8))
        XCTAssertEqual(login.status, 200)
        return ["X-CokacRemote-Session": try XCTUnwrap(login.json["session"] as? String)]
    }

    func testReadyTransientUnavailableAndRecoveryLifecycle() async throws {
        await server.setRemoteURL(serveURL)

        // Remote API calls are refused until a password is set and entered.
        let unset = try send("/api/status", headers: serveHeaders())
        XCTAssertEqual(unset.status, 401)
        XCTAssertEqual(unset.json["code"] as? String, "password-unset")
        let session = try await signIn()
        let anonymous = try send("/api/status", headers: serveHeaders())
        XCTAssertEqual(anonymous.status, 401)
        XCTAssertEqual(anonymous.json["code"] as? String, "password-required")

        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 200)
        XCTAssertEqual(try send("/api/status", headers: serveHeaders(extra: session)).status, 200)
        XCTAssertEqual(
            try send("/api/offer", method: "POST", headers: serveHeaders(origin: serveOrigin, extra: session), body: Data("{}".utf8)).status,
            200
        )

        await server.markRemoteUnavailable()

        for (path, method, origin, body) in [
            ("/", "GET", nil as String?, Data()),
            ("/api/status", "GET", nil as String?, Data()),
            ("/api/offer", "POST", serveOrigin as String?, Data("{}".utf8))
        ] {
            let resp = try send(path, method: method, headers: serveHeaders(origin: origin, extra: session), body: body)
            XCTAssertEqual(resp.status, 503, "Expected 503 for \(method) \(path)")
            XCTAssertEqual(resp.headers["retry-after"], "5")
            XCTAssertEqual(resp.json["error"] as? String, "Tailscale is reconnecting...")
        }

        await server.setRemoteURL(serveURL)

        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 200)
        XCTAssertEqual(try send("/api/status", headers: serveHeaders(extra: session)).status, 200)
        XCTAssertEqual(
            try send("/api/offer", method: "POST", headers: serveHeaders(origin: serveOrigin, extra: session), body: Data("{}".utf8)).status,
            200
        )

        // Logging out revokes the session immediately.
        XCTAssertEqual(
            try send("/api/auth/logout", method: "POST", headers: serveHeaders(origin: serveOrigin, extra: session)).status,
            200
        )
        XCTAssertEqual(try send("/api/status", headers: serveHeaders(extra: session)).status, 401)

        // The access log holds what happened, in order, and nothing that was typed.
        XCTAssertEqual(try send("/api/auth/password", method: "POST", headers: serveHeaders(origin: serveOrigin),
                                body: Data("not the password".utf8)).status, 401)
        accessLog.flush()
        let events = accessLog.tail(20).map { line in line.split(separator: " ").dropFirst().joined(separator: " ") }
        XCTAssertEqual(events, [
            "password-changed",
            "login-ok peer=100.64.0.99",
            "logout peer=100.64.0.99",
            "login-failed peer=100.64.0.99"
        ])
        let text = accessLog.tail(20).joined(separator: "\n")
        XCTAssertFalse(text.contains("serve availability password"))
        XCTAssertFalse(text.contains("not the password"))
        XCTAssertFalse(text.contains(session["X-CokacRemote-Session"] ?? "-"))
    }

    func testSecurityGuardsStillRejectWith403WhileUnavailable() async throws {
        await server.setRemoteURL(serveURL)
        await server.markRemoteUnavailable()

        // Unknown host (with and without X-Forwarded-For) -> 403.
        XCTAssertEqual(try send("/", headers: ["Host": "evil.ts.net:7443", "X-Forwarded-For": "100.64.0.99"]).status, 403)
        XCTAssertEqual(try send("/", headers: ["Host": "evil.ts.net:7443"]).status, 403)

        // Funnel header on retained host -> 403.
        let funnel = try send("/", headers: serveHeaders(extra: ["Tailscale-Funnel-Request": "1"]))
        XCTAssertEqual(funnel.status, 403)
        XCTAssertEqual(funnel.json["error"] as? String, "Private connection required.")

        // Missing X-Forwarded-For on retained host -> 403.
        let noXFF = try send("/", headers: ["Host": serveHost])
        XCTAssertEqual(noXFF.status, 403)
        XCTAssertEqual(noXFF.json["error"] as? String, "Unknown host.")

        // Non-GET /api/* with missing or mismatched Origin -> 403 (never 503).
        for path in ["/api/offer", "/api/files/upload"] {
            let missingOrigin = try send(path, method: "POST", headers: serveHeaders(), body: Data("{}".utf8))
            XCTAssertEqual(missingOrigin.status, 403, "Missing Origin on \(path)")
            XCTAssertEqual(missingOrigin.json["error"] as? String, "Open this action from CokacRemote.")

            let badOrigin = try send(
                path,
                method: "POST",
                headers: serveHeaders(origin: "https://evil.example"),
                body: Data("{}".utf8)
            )
            XCTAssertEqual(badOrigin.status, 403, "Mismatched Origin on \(path)")
            XCTAssertEqual(badOrigin.json["error"] as? String, "Open this action from CokacRemote.")
        }

        // Local loopback remains 200.
        XCTAssertEqual(try send("/").status, 200)
        XCTAssertEqual(try send("/api/status").status, 200)
    }

    func testTerminalClearAndNeverValidatedReturn403() async throws {
        // Never validated + markRemoteUnavailable -> 403, never 503.
        await server.markRemoteUnavailable()
        let neverValidated = try send("/", headers: serveHeaders())
        XCTAssertEqual(neverValidated.status, 403)
        XCTAssertEqual(neverValidated.json["error"] as? String, "Unknown host.")

        // Ready -> setRemoteURL(nil) -> 403.
        await server.setRemoteURL(serveURL)
        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 200)
        await server.setRemoteURL(nil)
        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 403)

        // Ready -> markRemoteUnavailable -> setRemoteURL(nil) -> 403.
        await server.setRemoteURL(serveURL)
        await server.markRemoteUnavailable()
        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 503)
        await server.setRemoteURL(nil)
        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 403)
    }

    func testAuthoritySwitchRejectsOldHostAndAcceptsNewHost() async throws {
        let newHost = "renamed.tail12345.ts.net:7443"
        let newURL = URL(string: "https://\(newHost)")!

        await server.setRemoteURL(serveURL)
        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 200)

        await server.setRemoteURL(newURL)
        XCTAssertEqual(try send("/", headers: serveHeaders()).status, 403)
        XCTAssertEqual(
            try send("/", headers: ["Host": newHost, "X-Forwarded-For": "100.64.0.99"]).status,
            200
        )
    }
}
