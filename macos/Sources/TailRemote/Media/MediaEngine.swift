import AppKit
import CoreGraphics
import Foundation

@MainActor
final class MediaEngine {
    private let backend: any MediaTransportBackend
    private var sessions: [String: ActiveSession] = [:]
    private var activity: NSObjectProtocol?
    private nonisolated(unsafe) var screenWakeObserver: NSObjectProtocol?
    private nonisolated(unsafe) var displayReconfigRegistered = false
    private var captureRestartTask: Task<Void, Never>?
    var onAllSessionsClosed: (() -> Void)?
    var onSessionCountChanged: ((Int) -> Void)?

    deinit {
        if let observer = screenWakeObserver {
            NSWorkspace.shared.notificationCenter.removeObserver(observer)
            screenWakeObserver = nil
        }
        if displayReconfigRegistered {
            CGDisplayRemoveReconfigurationCallback(
                Self.displayReconfigurationCallback,
                Unmanaged.passUnretained(self).toOpaque()
            )
            displayReconfigRegistered = false
        }
    }

    private func startDisplayObservers() {
        if screenWakeObserver == nil {
            screenWakeObserver = NSWorkspace.shared.notificationCenter.addObserver(
                forName: NSWorkspace.screensDidWakeNotification,
                object: nil,
                queue: .main
            ) { [weak self] _ in
                Task { @MainActor [weak self] in
                    self?.scheduleCaptureRestart()
                }
            }
        }
        if !displayReconfigRegistered {
            let status = CGDisplayRegisterReconfigurationCallback(
                Self.displayReconfigurationCallback,
                Unmanaged.passUnretained(self).toOpaque()
            )
            if status == .success {
                displayReconfigRegistered = true
            }
        }
    }

    private func stopDisplayObservers() {
        captureRestartTask?.cancel()
        captureRestartTask = nil
        if let observer = screenWakeObserver {
            NSWorkspace.shared.notificationCenter.removeObserver(observer)
            screenWakeObserver = nil
        }
        if displayReconfigRegistered {
            CGDisplayRemoveReconfigurationCallback(
                Self.displayReconfigurationCallback,
                Unmanaged.passUnretained(self).toOpaque()
            )
            displayReconfigRegistered = false
        }
    }

    private nonisolated static let displayReconfigurationCallback: CGDisplayReconfigurationCallBack = { _, flags, userInfo in
        guard let userInfo, !flags.contains(.beginConfigurationFlag) else { return }
        let relevant: CGDisplayChangeSummaryFlags = [
            .addFlag, .removeFlag, .enabledFlag, .disabledFlag, .mirrorFlag, .unMirrorFlag
        ]
        guard !flags.intersection(relevant).isEmpty else { return }
        let engine = Unmanaged<MediaEngine>.fromOpaque(userInfo).takeUnretainedValue()
        Task { @MainActor [weak engine] in
            engine?.scheduleCaptureRestart()
        }
    }

    private func scheduleCaptureRestart() {
        guard !sessions.isEmpty else { return }
        captureRestartTask?.cancel()
        captureRestartTask = Task { @MainActor [weak self] in
            try? await Task.sleep(for: .milliseconds(300))
            guard let self, !Task.isCancelled, !self.sessions.isEmpty else { return }
            await self.restartActiveCaptures()
        }
    }

    private func restartActiveCaptures() async {
        let activeSessions = Array(sessions)
        for (id, session) in activeSessions {
            guard !Task.isCancelled, sessions[id] === session else { continue }
            await session.restartCapture()
        }
    }

    private func updateActivity() {
        PlatformPower.setSessionActive(!sessions.isEmpty)
        onSessionCountChanged?(sessions.count)
        if sessions.isEmpty {
            stopDisplayObservers()
            if let token = activity {
                ProcessInfo.processInfo.endActivity(token)
                activity = nil
            }
        } else {
            startDisplayObservers()
            if activity == nil {
                activity = ProcessInfo.processInfo.beginActivity(
                    options: [.userInitiated, .latencyCritical],
                    reason: "Active TailRemote remote desktop session"
                )
            }
        }
    }

    init(backend: (any MediaTransportBackend)? = nil) {
        if let backend {
            self.backend = backend
        } else {
            #if !TAILREMOTE_RELEASE_APP
            do {
                self.backend = try MediaTransportRegistry.makeBackend()
            } catch {
                NSLog("TailRemote: %@; falling back to 'tailrtc'.", error.localizedDescription)
                self.backend = TailRTCBackend(useSystemAudioCapture: true)
            }
            #else
            self.backend = TailRTCBackend(useSystemAudioCapture: true)
            #endif
        }
    }

    var supportedCodecs: [String] { backend.supportedCodecs }
    var sessionCount: Int { sessions.count }
    var lastSessionError: String?

    func sessionSummaries() async -> [[String: Any]] {
        var summaries: [[String: Any]] = []
        for (id, session) in Array(sessions).insertionSorted(by: { $0.key < $1.key }) {
            let snap = await session.transport.snapshot()
            guard sessions[id] === session else { continue }
            var summary: [String: Any] = [
                "id": id,
                "direct": session.direct,
                "connectionState": snap.connectionState,
                "iceState": snap.iceState
            ]
            if let encoder = snap.encoder { summary["encoder"] = encoder }
            if let width = snap.width { summary["width"] = width }
            if let height = snap.height { summary["height"] = height }
            if let framesEncoded = snap.framesEncoded { summary["framesEncoded"] = framesEncoded }
            if let fps = snap.fps { summary["fps"] = fps }
            if !session.direct, let viewerID = session.viewer?.ID,
               let path = await TSAccess.connectionPath(for: viewerID) {
                summary["networkPath"] = path
            }
            summaries.append(summary)
        }
        return summaries
    }

    func isControlled(by nodeID: String) -> Bool {
        sessions.values.contains { $0.viewer?.ID == nodeID }
    }

    func hasViewer(address: String?) -> Bool {
        guard let address else { return false }
        return sessions.values.contains { $0.viewer?.TailscaleIPs?.contains(address) == true }
    }

    func endDirectViewers() {
        var ids: [String] = []
        for (id, session) in sessions where session.direct { ids.append(id) }
        for id in ids { close(sessionID: id) }
    }

    func endViewers(address: String?) {
        guard let address else { return }
        for (id, session) in sessions where session.viewer?.TailscaleIPs?.contains(address) == true {
            session.notifyDirectionChange()
            close(sessionID: id)
        }
    }

    func answer(sdp: String, displayID: CGDirectDisplayID, fps: Int, maxBitrateMbps: Int? = nil, showCursor: Bool = false, codec: String?,
                preferredCodec: String? = nil, hevcLevel: Int? = nil, maxCaptureSize: (width: Int, height: Int)? = nil, audio: Bool, hostIPs: [String], viewer: TSAccess.Node?, direct: Bool = false, switchDirection: Bool, trace: Bool = false) async throws -> (sessionID: String, sdp: String) {
        let id = UUID().uuidString
        let transport = try backend.makeSession()
        let capture = MediaCapture(transport: transport)
        #if !TAILREMOTE_RELEASE_APP
        var eventLogPath: String?
        if trace, let directory = FrameTrace.directory {
            capture.trace = FrameTrace(file: id + ".capture.csv", columns: "ptsMs,callbackMs,returnedMs,status,displayMs")
            eventLogPath = directory.appendingPathComponent(id + ".rtc").path
        }
        #else
        let eventLogPath: String? = nil
        #endif
        let session = ActiveSession(
            transport: transport,
            capture: capture,
            displayID: displayID,
            viewer: viewer,
            direct: direct
        )
        session.didFinish = { [weak self] in Task { @MainActor in self?.close(sessionID: id) } }
        session.didCaptureStop = { [weak self] in self?.scheduleCaptureRestart() }
        session.didStart = { [weak self] in self?.lastSessionError = nil }
        session.didFail = { [weak self] error in self?.lastSessionError = error.localizedDescription }
        session.wireCallbacks()

        sessions[id] = session
        updateActivity()
        do {
            // The opposite host can see this reservation before either side starts capture.
            if let viewer {
                try await PeerDiscovery.checkControlDirection(viewer, switchDirection: switchDirection)
            }
            guard sessions[id] != nil else { throw MediaError("Session closed.") }

            // Reproducible comparison arm. User sessions use WebRTC's live estimate.
            #if !TAILREMOTE_RELEASE_APP
            let fixedRateBps: Int? = capture.trace != nil &&
                ProcessInfo.processInfo.environment["TAILREMOTE_BENCHMARK_RATE"] == "fixed-6m" ? 6_000_000 : nil
            #else
            let fixedRateBps: Int? = nil
            #endif
            let options = MediaTransportOfferOptions(
                sdp: sdp,
                fps: fps,
                maxBitrateMbps: maxBitrateMbps,
                codec: codec,
                preferredCodec: preferredCodec,
                hevcLevel: hevcLevel,
                audio: audio,
                hostIPs: hostIPs,
                direct: direct,
                traceEventLogPath: eventLogPath,
                fixedBenchmarkBitrateBps: fixedRateBps
            )
            let result = try await transport.negotiateOffer(options) { limits in
                session.startPreparing(displayID: displayID, fps: fps, limits: limits, maxSize: maxCaptureSize, showCursor: showCursor)
            }
            guard sessions[id] != nil else { throw MediaError("Session closed.") }
            return (id, result.sdp)
        } catch {
            close(sessionID: id)
            throw error
        }
    }

    func updateStream(sessionID: String, maxBitrateMbps: Int?, updateBitrate: Bool, fps: Int?, showCursor: Bool? = nil) async throws -> Bool {
        guard let session = sessions[sessionID] else { return false }
        if fps != nil || showCursor != nil {
            return try await session.serializedSwitch { [weak self] in
                guard let self, self.sessions[sessionID] === session else { return false }
                guard session.transport.updateStream(maxBitrateMbps: maxBitrateMbps, updateBitrate: updateBitrate, fps: fps) else {
                    return false
                }
                try await session.waitUntilPrepared()
                guard self.sessions[sessionID] === session else { return false }
                try await session.capture.update(fps: fps, showCursor: showCursor)
                return true
            }
        }
        return session.transport.updateStream(maxBitrateMbps: maxBitrateMbps, updateBitrate: updateBitrate, fps: fps)
    }

    func switchDisplay(sessionID: String, displayID: CGDirectDisplayID, maxBitrateMbps: Int?, updateBitrate: Bool,
                       fps: Int?, showCursor: Bool? = nil) async throws -> Bool {
        guard let session = sessions[sessionID] else { return false }
        return try await session.serializedSwitch { [weak self] in
            guard let self, self.sessions[sessionID] === session else { return false }
            try await session.waitUntilPrepared()
            guard self.sessions[sessionID] === session else { return false }
            if session.capture.stream == nil {
                try await session.startMissingStream(displayID: displayID, fps: fps, showCursor: showCursor)
            } else {
                try await session.capture.switchDisplay(to: displayID, fps: fps, showCursor: showCursor)
            }
            guard self.sessions[sessionID] === session else { return false }
            guard session.transport.updateStream(maxBitrateMbps: maxBitrateMbps, updateBitrate: updateBitrate, fps: fps) else {
                return false
            }
            session.setDisplay(displayID)
            return true
        }
    }

    func refreshDisplayGeometry(displayID: CGDirectDisplayID) async {
        for (id, session) in Array(sessions) where session.displayID == displayID {
            _ = try? await session.serializedSwitch { [weak self] in
                guard let self, self.sessions[id] === session else { return }
                try await session.waitUntilPrepared()
                guard self.sessions[id] === session else { return }
                try await session.capture.refreshGeometry()
            }
        }
    }

    func broadcast(_ text: String) {
        for session in sessions.values {
            session.sendMessage(text)
        }
    }

    func enableAudio(sessionID: String, sdp: String) async throws -> String? {
        guard let session = sessions[sessionID] else { return nil }
        guard let answer = try await session.transport.renegotiateAudio(offerSDP: sdp) else { return nil }
        guard sessions[sessionID] != nil else { return nil }
        return answer
    }

    func stats(sessionID: String) async -> [String: Any]? {
        guard let session = sessions[sessionID] else { return nil }
        #if !TAILREMOTE_RELEASE_APP
        let includeExtended = session.capture.trace != nil
        #else
        let includeExtended = false
        #endif
        var result = await session.transport.stats(includeExtended: includeExtended)
        guard sessions[sessionID] === session else { return nil }
        if !session.direct, let viewerID = session.viewer?.ID,
           let path = await TSAccess.connectionPath(for: viewerID) {
            result["networkPath"] = path
        }
        #if !TAILREMOTE_RELEASE_APP
        if includeExtended {
            result["hostMonoMs"] = FrameTrace.nowMs
            result["hostWallMs"] = Date().timeIntervalSince1970 * 1000
        }
        #endif
        return result
    }

    func close(sessionID: String) {
        let removed = sessions.removeValue(forKey: sessionID)
        removed?.shutdown()
        updateActivity()
        if removed != nil && sessions.isEmpty {
            onAllSessionsClosed?()
        }
    }
}

@MainActor
private final class ActiveSession {
    private static let pictureReady = "video-ready".data(using: .utf8)!
    private static let requestKeyframe = "request-keyframe".data(using: .utf8)!

    let transport: any MediaTransportSession
    let capture: MediaCapture
    private(set) var displayID: CGDirectDisplayID
    let viewer: TSAccess.Node?
    let direct: Bool
    private let controls: PlatformInputSession

    var didFinish: (() -> Void)?
    var didCaptureStop: (() -> Void)?
    var didStart: (() -> Void)?
    var didFail: ((Error) -> Void)?

    private var connected = false
    private var captureStarted = false
    private var closed = false
    private var prepareTask: Task<Void, Error>?
    private var lastSwitchTask: Task<Void, Never>?
    private var cursorTask: Task<Void, Never>?
    private var lastCursorShape: String = "default"

    init(transport: any MediaTransportSession, capture: MediaCapture, displayID: CGDirectDisplayID, viewer: TSAccess.Node?, direct: Bool) {
        self.transport = transport
        self.capture = capture
        self.displayID = displayID
        self.viewer = viewer
        self.direct = direct
        self.controls = PlatformInputSession(display: displayID)
    }

    func setDisplay(_ newDisplayID: CGDirectDisplayID) {
        displayID = newDisplayID
        controls.setDisplay(newDisplayID)
    }

    func serializedSwitch<T>(_ body: @escaping @MainActor () async throws -> T) async throws -> T {
        let previous = lastSwitchTask
        let task = Task<T, Error> { @MainActor in
            _ = await previous?.value
            return try await body()
        }
        lastSwitchTask = Task { @MainActor in
            _ = try? await task.value
        }
        return try await task.value
    }

    func startPreparing(displayID: CGDirectDisplayID, fps: Int, limits: CaptureLimits, maxSize: (width: Int, height: Int)? = nil, showCursor: Bool) {
        prepareTask = Task { @MainActor [weak self] in
            guard let self, !self.closed else { throw MediaError("Session closed.") }
            do {
                try await self.capture.prepare(displayID: displayID, fps: fps, limits: limits, maxSize: maxSize, showCursor: showCursor)
                guard !self.closed, let stream = self.capture.stream else {
                    if let orphan = self.capture.detachStream() {
                        self.capture.removeOutput(from: orphan)
                    }
                    throw MediaError("Session closed.")
                }
                try await stream.startCapture()
                if self.closed {
                    try? await stream.stopCapture()
                    let detached = self.capture.detachStream() ?? stream
                    self.capture.removeOutput(from: detached)
                    throw MediaError("Session closed.")
                }
                self.captureStarted = true
                if self.connected {
                    self.capture.requestKeyframe()
                    self.didStart?()
                }
            } catch {
                if !self.closed {
                    self.didFail?(error)
                    NSLog("Capture start failed: %@", error.localizedDescription)
                    self.didFinish?()
                }
                throw error
            }
        }
    }

    func waitUntilPrepared() async throws {
        try await prepareTask?.value
    }

    func restartCapture() async {
        guard !closed, prepareTask != nil else { return }
        _ = try? await serializedSwitch { [weak self] in
            guard let self, !self.closed, self.prepareTask != nil else { return }
            try await self.waitUntilPrepared()
            guard !self.closed else { return }
            try await self.recreateCaptureStream()
        }
    }

    func startMissingStream(displayID: CGDirectDisplayID, fps: Int?, showCursor: Bool?) async throws {
        guard !closed else { throw MediaError("Session closed.") }
        if fps != nil || showCursor != nil {
            try await capture.update(fps: fps, showCursor: showCursor)
        }
        capture.resetFrameStateForRestart()
        try await createAndStartStream(displayID: displayID)
    }

    private func createAndStartStream(displayID: CGDirectDisplayID) async throws {
        do {
            try await capture.reprepare(displayID: displayID)
            guard !closed, let newStream = capture.stream else {
                if let orphan = capture.detachStream() {
                    capture.removeOutput(from: orphan)
                }
                return
            }
            try await newStream.startCapture()
            if closed {
                try? await newStream.stopCapture()
                let detached = capture.detachStream() ?? newStream
                capture.removeOutput(from: detached)
                return
            }
            captureStarted = true
        } catch {
            if let failed = capture.detachStream() {
                capture.removeOutput(from: failed)
            }
            throw error
        }
    }

    private func recreateCaptureStream() async throws {
        if let oldStream = capture.detachStream() {
            if captureStarted {
                captureStarted = false
                try? await oldStream.stopCapture()
            }
            capture.removeOutput(from: oldStream)
        }
        capture.resetFrameStateForRestart()
        guard !closed else { return }

        let retryDelaysMs = [0, 350, 750, 1500]
        var lastError: Error?
        for delayMs in retryDelaysMs {
            if delayMs > 0 {
                try? await Task.sleep(for: .milliseconds(delayMs))
            }
            guard !closed else { return }
            do {
                try await createAndStartStream(displayID: displayID)
                return
            } catch {
                lastError = error
            }
        }
        if let lastError, !closed {
            didFail?(lastError)
            NSLog("Screen capture restart failed: %@", lastError.localizedDescription)
            didFinish?()
        }
    }

    func wireCallbacks() {
        capture.didStop = { [weak self] in
            Task { @MainActor [weak self] in
                guard let self, !self.closed else { return }
                self.didCaptureStop?()
            }
        }
        let capture = self.capture
        transport.onFrameDropped = { [weak capture] in
            capture?.noteFrameDropped()
        }
        transport.onKeyframeRequest = { [weak capture] in
            capture?.requestKeyframe()
        }
        transport.onConnected = { [weak self] in
            guard let self, !self.closed, !self.connected else { return }
            self.connected = true
            self.startCursorPolling()
            if self.captureStarted {
                self.capture.requestKeyframe()
                self.didStart?()
            }
        }
        transport.onDisconnected = { [weak self] in
            self?.didFinish?()
        }
        transport.onDataChannelMessage = { [weak self] data in
            guard let self, !self.closed else { return }
            if let first = data.first, first >= 0x01 && first <= 0x06 {
                self.controls.handle(data)
            } else if data == Self.pictureReady {
                self.capture.viewerHasPicture()
            } else if data == Self.requestKeyframe {
                self.capture.requestKeyframe()
            } else {
                self.controls.handle(data)
            }
        }
    }

    func notifyDirectionChange() {
        sendMessage("direction-switched")
    }

    func sendMessage(_ text: String) {
        transport.sendDataChannelText(text)
    }

    func shutdown() {
        closed = true
        prepareTask?.cancel()
        prepareTask = nil
        cursorTask?.cancel()
        cursorTask = nil
        controls.releaseHeld()
        capture.stop()
        transport.close()
        let stream = capture.detachStream()
        if captureStarted, let stream {
            captureStarted = false
            let capture = self.capture
            Task { @MainActor in
                try? await stream.stopCapture()
                capture.removeOutput(from: stream)
                #if !TAILREMOTE_RELEASE_APP
                capture.trace?.flush()
                #endif
            }
        } else if let stream {
            capture.removeOutput(from: stream)
        }
    }

    private func startCursorPolling() {
        guard cursorTask == nil else { return }
        cursorTask = Task { @MainActor [weak self] in
            while let self, !Task.isCancelled, !self.closed {
                let shape = MediaEngine.currentCursorShape()
                if shape != self.lastCursorShape {
                    self.lastCursorShape = shape
                    self.sendMessage("{\"type\":\"cursor-shape\",\"cursor\":\"\(shape)\"}")
                }
                try? await Task.sleep(for: .milliseconds(75))
            }
        }
    }
}

extension MediaEngine {
    private static var colorSpaceHashCache: [NSColorSpace: UInt64] = [:]

    private static func colorSpaceFingerprint(_ cs: NSColorSpace) -> UInt64 {
        if let cached = colorSpaceHashCache[cs] {
            return cached
        }
        var hash: UInt64 = 0xcbf29ce484222325
        let prime: UInt64 = 0x100000001b3

        @inline(__always)
        func mixByte(_ byte: UInt8) {
            hash ^= UInt64(byte)
            hash &*= prime
        }

        @inline(__always)
        func mixUInt64(_ value: UInt64) {
            var v = value.littleEndian
            for _ in 0..<8 {
                mixByte(UInt8(truncatingIfNeeded: v))
                v >>= 8
            }
        }

        mixUInt64(UInt64(bitPattern: Int64(cs.colorSpaceModel.rawValue)))
        mixUInt64(UInt64(bitPattern: Int64(cs.numberOfColorComponents)))
        if let cgName = cs.cgColorSpace?.name as String? {
            mixByte(1)
            let utf8 = cgName.utf8
            mixUInt64(UInt64(utf8.count))
            for byte in utf8 {
                mixByte(byte)
            }
        } else {
            mixByte(0)
        }
        if let icc = cs.iccProfileData {
            mixByte(1)
            mixUInt64(UInt64(icc.count))
            icc.withUnsafeBytes { raw in
                guard let base = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return }
                let rawPtr = UnsafeRawPointer(base)
                var offset = 0
                let alignedEnd = raw.count & ~7
                while offset < alignedEnd {
                    hash ^= rawPtr.loadUnaligned(fromByteOffset: offset, as: UInt64.self).littleEndian
                    hash &*= prime
                    offset &+= 8
                }
                while offset < raw.count {
                    hash ^= UInt64(base[offset])
                    hash &*= prime
                    offset &+= 1
                }
            }
        } else {
            mixByte(0)
        }

        if colorSpaceHashCache.count >= 64 {
            colorSpaceHashCache.removeAll(keepingCapacity: true)
        }
        colorSpaceHashCache[cs] = hash
        return hash
    }

    static func cursorFingerprint(_ cursor: NSCursor) -> UInt64? {
        var hash: UInt64 = 0xcbf29ce484222325
        let prime: UInt64 = 0x100000001b3

        @inline(__always)
        func mixByte(_ byte: UInt8) {
            hash ^= UInt64(byte)
            hash &*= prime
        }

        @inline(__always)
        func mixUInt64(_ value: UInt64) {
            var v = value.littleEndian
            for _ in 0..<8 {
                mixByte(UInt8(truncatingIfNeeded: v))
                v >>= 8
            }
        }

        @inline(__always)
        func mixBytes(_ ptr: UnsafePointer<UInt8>, count: Int) {
            let raw = UnsafeRawPointer(ptr)
            var offset = 0
            let alignedEnd = count & ~7
            while offset < alignedEnd {
                let word = raw.loadUnaligned(fromByteOffset: offset, as: UInt64.self).littleEndian
                hash ^= word
                hash &*= prime
                offset &+= 8
            }
            while offset < count {
                hash ^= UInt64(ptr[offset])
                hash &*= prime
                offset &+= 1
            }
        }

        @inline(__always)
        func mixPlane(_ ptr: UnsafePointer<UInt8>, rowBytes: Int, bytesPerRow: Int, height: Int) {
            guard rowBytes > 0 else { return }
            if rowBytes == bytesPerRow {
                mixBytes(ptr, count: rowBytes * height)
            } else {
                for row in 0..<height {
                    mixBytes(ptr.advanced(by: row * bytesPerRow), count: rowBytes)
                }
            }
        }

        let hotSpot = cursor.hotSpot
        mixUInt64((hotSpot.x + 0.0).bitPattern)
        mixUInt64((hotSpot.y + 0.0).bitPattern)
        let imageSize = cursor.image.size
        mixUInt64((imageSize.width + 0.0).bitPattern)
        mixUInt64((imageSize.height + 0.0).bitPattern)

        let reps = cursor.image.representations
        var allReadableBitmaps = !reps.isEmpty
        if allReadableBitmaps {
            for rep in reps {
                guard let bitmap = rep as? NSBitmapImageRep,
                      bitmap.pixelsWide > 0,
                      bitmap.pixelsHigh > 0,
                      bitmap.bitsPerPixel > 0,
                      bitmap.bitmapData != nil else {
                    allReadableBitmaps = false
                    break
                }
                if bitmap.isPlanar {
                    let planeCount = bitmap.numberOfPlanes
                    guard planeCount > 0, planeCount <= 5 else {
                        allReadableBitmaps = false
                        break
                    }
                    var planes = [UnsafeMutablePointer<UInt8>?](repeating: nil, count: 5)
                    planes.withUnsafeMutableBufferPointer { buf in
                        bitmap.getBitmapDataPlanes(buf.baseAddress!)
                    }
                    for i in 0..<planeCount where planes[i] == nil {
                        allReadableBitmaps = false
                        break
                    }
                    if !allReadableBitmaps { break }
                }
            }
        }

        if allReadableBitmaps {
            mixByte(1)
            mixUInt64(UInt64(reps.count))
            for rawRep in reps {
                guard let rep = rawRep as? NSBitmapImageRep, let data = rep.bitmapData else { continue }
                mixUInt64(UInt64(bitPattern: Int64(rep.pixelsWide)))
                mixUInt64(UInt64(bitPattern: Int64(rep.pixelsHigh)))
                mixUInt64(UInt64(bitPattern: Int64(rep.bitsPerPixel)))
                mixUInt64(UInt64(bitPattern: Int64(rep.bitsPerSample)))
                mixUInt64(UInt64(bitPattern: Int64(rep.samplesPerPixel)))
                mixUInt64(UInt64(rep.bitmapFormat.rawValue))
                mixByte(rep.isPlanar ? 1 : 0)
                mixUInt64(UInt64(bitPattern: Int64(rep.numberOfPlanes)))
                let colorSpaceUTF8 = rep.colorSpaceName.rawValue.utf8
                mixUInt64(UInt64(colorSpaceUTF8.count))
                for byte in colorSpaceUTF8 {
                    mixByte(byte)
                }
                mixUInt64(colorSpaceFingerprint(rep.colorSpace))

                if rep.isPlanar {
                    let planeCount = rep.numberOfPlanes
                    var planes = [UnsafeMutablePointer<UInt8>?](repeating: nil, count: 5)
                    planes.withUnsafeMutableBufferPointer { buf in
                        rep.getBitmapDataPlanes(buf.baseAddress!)
                    }
                    let bitsPerPlanePixel = rep.bitsPerSample > 0 ? rep.bitsPerSample : rep.bitsPerPixel
                    let rowBytes = min(rep.bytesPerRow, (rep.pixelsWide * bitsPerPlanePixel + 7) / 8)
                    for planeIndex in 0..<planeCount {
                        mixUInt64(UInt64(planeIndex))
                        if let planePtr = planes[planeIndex] {
                            mixPlane(planePtr, rowBytes: rowBytes, bytesPerRow: rep.bytesPerRow, height: rep.pixelsHigh)
                        }
                    }
                } else {
                    let rowBytes = min(rep.bytesPerRow, (rep.pixelsWide * rep.bitsPerPixel + 7) / 8)
                    mixPlane(data, rowBytes: rowBytes, bytesPerRow: rep.bytesPerRow, height: rep.pixelsHigh)
                }
            }
            return hash
        }

        guard let tiff = cursor.image.tiffRepresentation else { return nil }
        mixByte(2)
        tiff.withUnsafeBytes { raw in
            if let base = raw.baseAddress?.assumingMemoryBound(to: UInt8.self), raw.count > 0 {
                mixBytes(base, count: raw.count)
            }
        }
        return hash
    }

    private static let knownCursorShapes: [UInt64: String] = {
        let pairs: [(NSCursor, String)] = [
            (.arrow, "default"),
            (.iBeam, "text"),
            (.iBeamCursorForVerticalLayout, "text"),
            (.pointingHand, "pointer"),
            (.openHand, "grab"),
            (.closedHand, "grabbing"),
            (.resizeLeftRight, "ew-resize"),
            (.resizeLeft, "ew-resize"),
            (.resizeRight, "ew-resize"),
            (.resizeUpDown, "ns-resize"),
            (.resizeUp, "ns-resize"),
            (.resizeDown, "ns-resize"),
            (.crosshair, "crosshair"),
            (.operationNotAllowed, "not-allowed"),
        ]
        var table: [UInt64: String] = [:]
        table.reserveCapacity(pairs.count)
        for (cursor, name) in pairs {
            guard let fingerprint = cursorFingerprint(cursor) else { continue }
            if table[fingerprint] == nil {
                table[fingerprint] = name
            }
        }
        return table
    }()

    static func cursorShape(for cursor: NSCursor) -> String {
        guard let fingerprint = cursorFingerprint(cursor) else { return "default" }
        return knownCursorShapes[fingerprint] ?? "default"
    }

    static func currentCursorShape() -> String {
        guard let current = NSCursor.currentSystem else { return "default" }
        return cursorShape(for: current)
    }
}
