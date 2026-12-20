import Foundation

/// The requests this host makes to other devices on the tailnet: asking a peer what it
/// is, which way control runs between the two, and passing on a wake request.
///
/// The other end is whatever answers on port 7443 of a tailnet device, so its reply is not
/// trusted to be small, prompt or final. A reply is cut off at `maxResponseBytes`, the
/// whole exchange ends after `deadline` seconds however slowly bytes keep arriving, and a
/// redirect is never followed: it is handed back as the 3xx reply it is, which every
/// caller treats as a failure. Without these a single device could make this host hold an
/// endless reply in memory, keep peer discovery from ever finishing, or send this host's
/// request on to an address of its choosing.
final class PeerHTTP: NSObject, URLSessionDataDelegate, @unchecked Sendable {
    typealias Completion = @Sendable (Data?, URLResponse?, Error?) -> Void

    struct ResponseTooLarge: Error {}
    struct DeadlineExceeded: Error {}

    static let shared = PeerHTTP()
    /// The replies asked for here are a few hundred bytes of JSON.
    static let defaultMaxResponseBytes = 64 * 1024

    private struct Exchange {
        var body = Data()
        var failure: Error?
        let completion: Completion
    }

    private let maxResponseBytes: Int
    private let lock = NSLock()
    private var exchanges: [Int: Exchange] = [:]
    private var session: URLSession!

    init(maxResponseBytes: Int = PeerHTTP.defaultMaxResponseBytes) {
        self.maxResponseBytes = maxResponseBytes
        super.init()
        let config = URLSessionConfiguration.ephemeral
        config.connectionProxyDictionary = [:]
        session = URLSession(configuration: config, delegate: self, delegateQueue: nil)
    }

    /// Sends one request. `completion` is called exactly once, on a background queue, with
    /// the body only when the exchange finished within the limits. The request's own
    /// `timeoutInterval` still ends an exchange that goes quiet; `deadline` ends one that
    /// does not.
    func send(_ request: URLRequest, deadline: TimeInterval, completion: @escaping Completion) {
        let task = session.dataTask(with: request)
        lock.withLock { exchanges[task.taskIdentifier] = Exchange(completion: completion) }
        DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + deadline) { [weak self, weak task] in
            guard let self, let task else { return }
            self.end(task, because: DeadlineExceeded())
        }
        task.resume()
    }

    /// Stops an exchange that is still open and remembers why. The completion is called
    /// from `didCompleteWithError`, as for every other ending.
    private func end(_ task: URLSessionTask, because failure: Error) {
        let open = lock.withLock { () -> Bool in
            guard exchanges[task.taskIdentifier] != nil else { return false }
            if exchanges[task.taskIdentifier]?.failure == nil {
                exchanges[task.taskIdentifier]?.failure = failure
            }
            return true
        }
        if open { task.cancel() }
    }

    // MARK: - URLSession

    func urlSession(
        _ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
        newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void
    ) {
        completionHandler(nil)
    }

    func urlSession(
        _ session: URLSession, dataTask: URLSessionDataTask, didReceive response: URLResponse,
        completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
    ) {
        // A declared length over the limit is refused before any of it is read. A reply
        // that declares none, or lies, is caught as its bytes arrive.
        guard response.expectedContentLength <= Int64(maxResponseBytes) else {
            end(dataTask, because: ResponseTooLarge())
            completionHandler(.cancel)
            return
        }
        completionHandler(.allow)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
        let id = dataTask.taskIdentifier
        let tooLarge = lock.withLock { () -> Bool in
            guard let exchange = exchanges[id], exchange.failure == nil else { return false }
            guard exchange.body.count + data.count <= maxResponseBytes else { return true }
            exchanges[id]?.body.append(data)
            return false
        }
        if tooLarge { end(dataTask, because: ResponseTooLarge()) }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        guard let exchange = lock.withLock({ exchanges.removeValue(forKey: task.taskIdentifier) }) else { return }
        if let failure = exchange.failure ?? error {
            exchange.completion(nil, task.response, failure)
        } else {
            exchange.completion(exchange.body, task.response, nil)
        }
    }
}
