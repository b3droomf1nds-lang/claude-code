import ARKit
import AVFoundation
import SwiftUI

enum Expression: String, CaseIterable, Identifiable {
    case relaxed = "Relaxed", teeth = "Teeth showing"
    var id: String { rawValue }
    var cue: String {
        self == .relaxed ? "Relax your face. Lips closed, teeth lightly together."
                         : "Show your teeth, and keep them lightly together."
    }
}

struct ScanStep {
    let say: String, show: String
    let seconds: Double
}

/// Runs the camera, talks the person through the scan and hands depth frames to the engine.
final class ScanSession: NSObject, ObservableObject, ARSessionDelegate {
    enum Phase: Equatable { case home, positioning, capturing, processing, done, failed(String) }

    // Timed rather than triggered by head angle: tracking drops out side-on, and the
    // person can't see the screen then, so the voice sets the pace.
    static let steps = [
        ScanStep(say: "Look straight ahead and hold still.", show: "Look straight", seconds: 2.5),
        ScanStep(say: "Slowly turn your head left, all the way to the side.", show: "Turn left slowly", seconds: 6),
        ScanStep(say: "Slowly back to the middle.", show: "Back to the middle", seconds: 4.5),
        ScanStep(say: "Now slowly right, all the way.", show: "Turn right slowly", seconds: 6),
        ScanStep(say: "Slowly back to the middle.", show: "Back to the middle", seconds: 4.5),
        ScanStep(say: "Slowly tip your chin up.", show: "Chin up", seconds: 3.5),
        ScanStep(say: "And slowly down.", show: "Chin down", seconds: 4.5),
        ScanStep(say: "Back to the middle.", show: "Back to the middle", seconds: 2.5),
    ]
    static let totalSeconds = steps.reduce(0) { $0 + $1.seconds }

    @Published var phase = Phase.home
    @Published var expression = Expression.relaxed
    @Published var hint = ""
    @Published var positionOK = false
    @Published var stepIndex = 0
    @Published var captureFraction = 0.0
    @Published var processFraction = 0.0
    @Published var result = FFResult()
    @Published var files: [URL] = []
    @Published var warnings: [String] = []

    let session = ARSession()
    let engine = ff_create()!
    private let queue = DispatchQueue(label: "scan.frames", qos: .userInitiated)
    private let voice = AVSpeechSynthesizer()
    private var ticker: Timer?
    private var startedAt = 0.0

    // Touched only on `queue`.
    private var recording = false
    private var lastDepthTime = 0.0
    private var lastHintTime = 0.0
    private var goodSince: Double?
    private var restExpression: [ARFaceAnchor.BlendShapeLocation: Float] = [:]
    private var restCount = 0
    private var movedFrames = 0
    private var yawRange: (Float, Float) = (0, 0)
    private var notes: [String] = []

    private static let frameGap = 0.12
    private static let maxFrames = 300
    private static let watched: [ARFaceAnchor.BlendShapeLocation] = [
        .jawOpen, .jawForward, .jawLeft, .jawRight, .mouthSmileLeft, .mouthSmileRight,
        .mouthPucker, .mouthFunnel, .mouthUpperUpLeft, .mouthUpperUpRight, .cheekPuff, .browInnerUp,
    ]

    override init() {
        super.init()
        session.delegate = self
        session.delegateQueue = queue
    }
    deinit { ff_destroy(engine) }

    // MARK: Flow

    func begin() {
        AVCaptureDevice.requestAccess(for: .video) { ok in
            DispatchQueue.main.async {
                guard ok else {
                    self.phase = .failed("Camera access is off. Turn it on in Settings, Face Scanner, Camera.")
                    return
                }
                self.startCamera()
            }
        }
    }

    private func startCamera() {
        queue.sync {
            ff_clear(engine)
            recording = false; lastDepthTime = 0; goodSince = nil
            restExpression = [:]; restCount = 0; movedFrames = 0; yawRange = (0, 0); notes = []
        }
        files = []; warnings = []; positionOK = false; hint = "Looking for your face"
        UIApplication.shared.isIdleTimerDisabled = true
        try? AVAudioSession.sharedInstance().setCategory(.playback, options: .duckOthers)
        session.run(ARFaceTrackingConfiguration(), options: [.resetTracking, .removeExistingAnchors])
        phase = .positioning
        say("Prop the phone up at eye level, about thirty centimetres away. " + expression.cue)
    }

    func startCapture() {
        guard phase == .positioning else { return }
        phase = .capturing
        stepIndex = 0; captureFraction = 0
        startedAt = CACurrentMediaTime()
        queue.async { self.recording = true }
        say(Self.steps[0].say)
        ticker = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in self?.tick() }
    }

    private func tick() {
        let t = CACurrentMediaTime() - startedAt
        captureFraction = min(1, t / Self.totalSeconds)
        var end = 0.0
        for (i, s) in Self.steps.enumerated() {
            end += s.seconds
            if t < end {
                if i != stepIndex { stepIndex = i; say(s.say) }
                return
            }
        }
        finishCapture()
    }

    func cancel() {
        stopCamera()
        queue.async { self.recording = false; ff_clear(self.engine) }
        phase = .home
    }

    private func stopCamera() {
        ticker?.invalidate(); ticker = nil
        voice.stopSpeaking(at: .immediate)
        session.pause()
        UIApplication.shared.isIdleTimerDisabled = false
    }

    private func finishCapture() {
        stopCamera()
        say("Done. Building your model.")
        phase = .processing
        processFraction = 0
        UIApplication.shared.isIdleTimerDisabled = true
        let kind = expression
        queue.async { self.process(kind) }
    }

    private func process(_ kind: Expression) {
        recording = false
        let me = Unmanaged.passUnretained(self).toOpaque()
        let r = ff_process(engine, ff_default_params(), { f, user in
            let s = Unmanaged<ScanSession>.fromOpaque(user!).takeUnretainedValue()
            DispatchQueue.main.async { s.processFraction = Double(f) }
        }, me)
        var warn: [String] = []
        if yawRange.0 > -30 || yawRange.1 < 30 { warn.append("One side was barely seen. Turn your head further next time.") }
        if movedFrames > 25 { warn.append("Your expression changed during the scan, so \(movedFrames) frames were skipped.") }
        if r.ok == 1 && Double(r.frames_used) < Double(r.frames_in) * 0.6 { warn.append("Many frames didn't line up. Turn more slowly next time.") }
        let saved = r.ok == 1 ? save(kind, r) : []
        if r.ok == 1 && saved.isEmpty { warn.append("The scan couldn't be saved. Check that the phone has free space.") }
        DispatchQueue.main.async {
            UIApplication.shared.isIdleTimerDisabled = false
            self.result = r; self.files = saved; self.warnings = warn
            self.phase = r.ok == 1 ? .done : .failed(Self.text(r))
        }
    }

    private static func text(_ r: FFResult) -> String {
        withUnsafeBytes(of: r.message) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
    }

    // MARK: Files

    static var folder: URL { FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0] }

    private func save(_ kind: Expression, _ r: FFResult) -> [URL] {
        let f = DateFormatter(); f.locale = Locale(identifier: "en_US_POSIX"); f.dateFormat = "yyyy-MM-dd HH.mm.ss"
        let name = "\(f.string(from: Date())) \(kind.rawValue)"
        let dir = Self.folder.appendingPathComponent(name, isDirectory: true)
        do { try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true) } catch { return [] }
        let ply = dir.appendingPathComponent("\(name).ply"), obj = dir.appendingPathComponent("\(name).obj")
        let stl = dir.appendingPathComponent("\(name).stl"), log = dir.appendingPathComponent("report.txt")
        guard ff_write_ply(engine, ply.path) == 1, ff_write_obj(engine, obj.path) == 1, ff_write_stl(engine, stl.path) == 1 else {
            try? FileManager.default.removeItem(at: dir)
            return []
        }
        // Numbers only: no picture or shape data, so it is safe to share when something looks off.
        let report = """
        frames \(r.frames_used)/\(r.frames_in), align \(r.align_rmse_mm) mm, repeat p50 \(r.repeat_p50_mm) p90 \(r.repeat_p90_mm) mm
        vertices \(r.vertices), triangles \(r.triangles), yaw \(yawRange.0)...\(yawRange.1), expression skips \(movedFrames)
        \(notes.joined(separator: "\n"))
        frame, used, rmse, overlap, tracking
        \(String(cString: ff_log(engine)))
        """
        try? report.write(to: log, atomically: true, encoding: .utf8)
        return [ply, obj, stl, log]
    }

    // MARK: Camera frames (on `queue`)

    func session(_ session: ARSession, didUpdate frame: ARFrame) {
        guard let raw = frame.capturedDepthData, frame.capturedDepthDataTimestamp - lastDepthTime >= Self.frameGap else { return }
        lastDepthTime = frame.capturedDepthDataTimestamp
        let face = frame.anchors.compactMap { $0 as? ARFaceAnchor }.first { $0.isTracked }
        guard recording else { guide(frame, face); return }
        guard ff_frame_count(engine) < Self.maxFrames else { return }

        var pose: simd_float4x4?
        if let face {
            let (yaw, pitch, _) = Self.angles(frame, face)
            yawRange = (min(yawRange.0, yaw), max(yawRange.1, yaw))
            if abs(yaw) < 35 && abs(pitch) < 25 && expressionMoved(face) { movedFrames += 1; return }
            // ARKit cameras look down -z with y up; the engine uses z forward, y down.
            let flip = simd_float4x4(diagonal: SIMD4(1, -1, -1, 1))
            pose = face.transform.inverse * frame.camera.transform * flip
        }
        add(raw, frame, pose)
    }

    private func add(_ raw: AVDepthData, _ frame: ARFrame, _ pose: simd_float4x4?) {
        let data = raw.converting(toDepthDataType: kCVPixelFormatType_DepthFloat32)
        let depth = data.depthDataMap, image = frame.capturedImage
        CVPixelBufferLockBaseAddress(depth, .readOnly); CVPixelBufferLockBaseAddress(image, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(depth, .readOnly); CVPixelBufferUnlockBaseAddress(image, .readOnly) }
        guard let d = CVPixelBufferGetBaseAddress(depth) else { return }
        let w = CVPixelBufferGetWidth(depth), h = CVPixelBufferGetHeight(depth)
        let K = frame.camera.intrinsics, res = frame.camera.imageResolution
        let sx = Float(w) / Float(res.width), sy = Float(h) / Float(res.height)
        let fx = K[0][0] * sx, fy = K[1][1] * sy
        let cx = (K[2][0] + 0.5) * sx - 0.5, cy = (K[2][1] + 0.5) * sy - 0.5
        if notes.isEmpty {
            notes.append("depth \(w)x\(h), image \(Int(res.width))x\(Int(res.height)), f \(fx) \(fy), c \(cx) \(cy), filtered \(data.isDepthDataFiltered), absolute \(data.depthDataAccuracy == .absolute)")
            if let c = data.cameraCalibrationData {
                let s = Float(w) / Float(c.intrinsicMatrixReferenceDimensions.width)
                notes.append("calibration f \(c.intrinsicMatrix[0][0] * s) \(c.intrinsicMatrix[1][1] * s)")
            }
        }
        let planar = CVPixelBufferGetPlaneCount(image) == 2
        let luma = planar ? CVPixelBufferGetBaseAddressOfPlane(image, 0)?.assumingMemoryBound(to: UInt8.self) : nil
        let chroma = planar ? CVPixelBufferGetBaseAddressOfPlane(image, 1)?.assumingMemoryBound(to: UInt8.self) : nil
        func send(_ m: UnsafePointer<Float>?) {
            ff_add_frame(engine, d.assumingMemoryBound(to: Float.self), Int32(w), Int32(h), Int32(CVPixelBufferGetBytesPerRow(depth)),
                         fx, fy, cx, cy,
                         luma, Int32(CVPixelBufferGetWidth(image)), Int32(CVPixelBufferGetHeight(image)),
                         Int32(planar ? CVPixelBufferGetBytesPerRowOfPlane(image, 0) : 0),
                         chroma, Int32(planar ? CVPixelBufferGetBytesPerRowOfPlane(image, 1) : 0), m)
        }
        if let pose {
            let c = pose.columns
            send([c.0.x, c.0.y, c.0.z, c.0.w, c.1.x, c.1.y, c.1.z, c.1.w, c.2.x, c.2.y, c.2.z, c.2.w, c.3.x, c.3.y, c.3.z, c.3.w])
        } else { send(nil) }
    }

    /// Yaw and pitch in degrees and distance in metres, as seen from a phone held upright.
    /// The camera's own axes are landscape: its y is the phone's right, its -x is up.
    private static func angles(_ frame: ARFrame, _ face: ARFaceAnchor) -> (yaw: Float, pitch: Float, distance: Float) {
        let m = frame.camera.transform.inverse * face.transform
        let f = m.columns.2, p = m.columns.3
        return (atan2(f.y, f.z) * 180 / .pi, asin(max(-1, min(1, -f.x))) * 180 / .pi, simd_length(SIMD3(p.x, p.y, p.z)))
    }

    /// Learns the expression held at the start, then flags frames where the face has moved.
    private func expressionMoved(_ face: ARFaceAnchor) -> Bool {
        let now = Self.watched.map { ($0, face.blendShapes[$0]?.floatValue ?? 0) }
        if restCount < 12 {
            for (k, v) in now { restExpression[k] = ((restExpression[k] ?? 0) * Float(restCount) + v) / Float(restCount + 1) }
            restCount += 1
            return false
        }
        return now.contains { abs($0.1 - (restExpression[$0.0] ?? 0)) > 0.3 }
    }

    private func guide(_ frame: ARFrame, _ face: ARFaceAnchor?) {
        guard frame.timestamp - lastHintTime > 0.2 else { return }
        lastHintTime = frame.timestamp
        var text = "Looking for your face", ok = false
        if let face {
            let (yaw, pitch, dist) = Self.angles(frame, face)
            // Measured to the middle of the head, several centimetres behind the nose.
            if dist < 0.30 { text = "Move back a little" }
            else if dist > 0.45 { text = "Move closer" }
            else if abs(yaw) > 15 || abs(pitch) > 20 { text = "Look straight at the phone" }
            else { text = "Perfect. Tap Start"; ok = true }
        }
        DispatchQueue.main.async { if self.phase == .positioning { self.hint = text; self.positionOK = ok } }
    }

    func session(_ session: ARSession, didFailWithError error: Error) {
        DispatchQueue.main.async {
            self.stopCamera()
            self.phase = .failed("The camera stopped: \(error.localizedDescription)")
        }
    }

    func sessionWasInterrupted(_ session: ARSession) {
        DispatchQueue.main.async {
            guard self.phase == .capturing else { return }
            self.stopCamera()
            self.phase = .failed("The scan was interrupted. Try again without leaving the app.")
        }
    }

    private func say(_ s: String) {
        voice.stopSpeaking(at: .immediate)
        let u = AVSpeechUtterance(string: s)
        u.voice = AVSpeechSynthesisVoice(language: "en-US")
        voice.speak(u)
    }
}
