import Foundation

final class DirectNetworkAdvertiser: NSObject, NetServiceDelegate, @unchecked Sendable {
    static let serviceType = "_tailremote._tcp."
    static let serviceDomain = "local."

    private let lock = NSLock()
    private var thread: Thread?
    private var runLoop: CFRunLoop?
    private var service: NetService?
    private var published = false

    deinit {
        stop()
    }

    static func buildTXTRecord(
        name: String,
        host: String?,
        port: UInt16,
        scheme: String = "http"
    ) -> [String: Data] {
        let trimmedName = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let displayName = trimmedName.isEmpty ? "Mac" : trimmedName
        var txt: [String: Data] = [
            "name": Data(displayName.utf8),
            "os": Data("macOS".utf8),
            "port": Data(String(port).utf8),
            "scheme": Data(scheme.utf8),
        ]
        if let host {
            let trimmedHost = host.trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmedHost.isEmpty {
                txt["host"] = Data(trimmedHost.utf8)
            }
        }
        return txt
    }

    func start(
        name: String? = nil,
        host: String? = nil,
        port: UInt16,
        scheme: String = "http"
    ) {
        stop()
        guard port > 0 else { return }

        let resolvedName = (name ?? Host.current().localizedName ?? "Mac")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let displayName = resolvedName.isEmpty ? "Mac" : resolvedName
        let resolvedHost = host ?? DirectNetwork.interfaces().first?.address
        let txtData = NetService.data(
            fromTXTRecord: Self.buildTXTRecord(
                name: displayName,
                host: resolvedHost,
                port: port,
                scheme: scheme
            )
        )

        let ready = DispatchSemaphore(value: 0)
        let worker = Thread { [weak self] in
            guard let self else {
                ready.signal()
                return
            }
            let rl = RunLoop.current
            let cfRL = rl.getCFRunLoop()
            let svc = NetService(
                domain: Self.serviceDomain,
                type: Self.serviceType,
                name: displayName,
                port: Int32(port)
            )
            svc.delegate = self
            svc.setTXTRecord(txtData)
            svc.schedule(in: rl, forMode: .common)
            svc.publish()

            self.lock.lock()
            self.runLoop = cfRL
            self.service = svc
            self.published = true
            self.lock.unlock()
            ready.signal()

            CFRunLoopRun()

            self.lock.lock()
            let activeService = self.service
            self.service = nil
            self.runLoop = nil
            self.published = false
            self.lock.unlock()

            if let activeService {
                activeService.delegate = nil
                activeService.stop()
                activeService.remove(from: rl, forMode: .common)
            }
        }
        worker.name = "TailRemote.DirectBonjour"

        lock.lock()
        thread = worker
        lock.unlock()

        worker.start()
        _ = ready.wait(timeout: .now() + .seconds(2))
    }

    func stop() {
        lock.lock()
        let activeThread = thread
        let activeRunLoop = runLoop
        let activeService = service
        thread = nil
        runLoop = nil
        service = nil
        published = false
        lock.unlock()

        if let activeRunLoop {
            let done = DispatchSemaphore(value: 0)
            CFRunLoopPerformBlock(activeRunLoop, CFRunLoopMode.commonModes.rawValue) {
                if let activeService {
                    activeService.delegate = nil
                    activeService.stop()
                    activeService.remove(from: .current, forMode: .common)
                }
                CFRunLoopStop(activeRunLoop)
                done.signal()
            }
            CFRunLoopWakeUp(activeRunLoop)
            if Thread.current != activeThread {
                _ = done.wait(timeout: .now() + .seconds(2))
            }
        }
    }

    var isAdvertising: Bool {
        lock.lock()
        defer { lock.unlock() }
        return published
    }

    func netService(_ sender: NetService, didNotPublish errorDict: [String: NSNumber]) {
        NSLog("TailRemote Bonjour: failed to publish %@", errorDict.description)
    }
}
