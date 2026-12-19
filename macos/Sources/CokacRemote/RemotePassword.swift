import CPasswordAuth
import Foundation

struct RemoteGrant: Sendable {
    let store: RemotePassword
    let id: UInt64
    var valid: Bool { store.isLive(id) }
}

// The shared C implementation synchronizes all mutations, including revocation
// during Argon2 verification. Only the HTTP server actor writes settings.
final class RemotePassword: @unchecked Sendable {
    private let state: OpaquePointer

    init(record: String) {
        guard let auth = tr_auth_create(record) else { fatalError("Cannot initialize remote authentication") }
        state = auth
    }

    deinit { tr_auth_free(state) }

    func isLive(_ id: UInt64) -> Bool { tr_auth_live(state, id) }
    var isSet: Bool { tr_auth_has_password(state) }
    func replace(_ record: String) { tr_auth_replace(state, record) }

    static func verifier(for password: String) -> String? {
        var result = [CChar](repeating: 0, count: Int(TR_AUTH_RECORD_CAP))
        guard tr_password_hash(password, password.utf8.count, &result) else { return nil }
        return String(cString: result)
    }

    func route(peer: String, method: String, path: String, session: String, cookie: String,
               body: Data) -> (RemoteGrant?, HostResponse?) {
        var result = tr_auth_reply()
        let status = body.withUnsafeBytes { bytes in
            tr_auth_route(state, peer, method, path, session, cookie,
                          bytes.bindMemory(to: CChar.self).baseAddress, bytes.count, &result)
        }
        guard status != 0 else {
            // Discovery routes and cookie-authorized downloads carry no grant.
            return (result.id == 0 ? nil : RemoteGrant(store: self, id: result.id), nil)
        }
        var headers: [String: String] = ["cache-control": "no-store"]
        if result.retry_after > 0 { headers["retry-after"] = String(result.retry_after) }
        let setCookie = withUnsafeBytes(of: result.cookie) {
            String(decoding: $0.prefix(while: { $0 != 0 }), as: UTF8.self)
        }
        if !setCookie.isEmpty { headers["set-cookie"] = setCookie }
        let json = withUnsafeBytes(of: result.json) { Data($0.prefix(while: { $0 != 0 })) }
        return (nil, HostResponse(status: Int(status), type: "application/json", body: json, extraHeaders: headers))
    }
}
