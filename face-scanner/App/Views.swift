import ARKit
import SceneKit
import SwiftUI

private let accent = Color(red: 0.35, green: 0.85, blue: 0.75)

struct BigButton: View {
    let title: String
    var enabled = true
    let action: () -> Void
    var body: some View {
        Button(action: action) {
            Text(title).font(.headline).frame(maxWidth: .infinity, minHeight: 54)
                .background(enabled ? accent : Color.gray.opacity(0.4)).foregroundColor(.black).clipShape(RoundedRectangle(cornerRadius: 14))
        }
        .disabled(!enabled)
    }
}

struct HomeView: View {
    @ObservedObject var scan: ScanSession
    @State private var saved: [URL] = []
    @State private var toDelete: URL?

    var body: some View {
        VStack(alignment: .leading, spacing: 18) {
            Text("Face Scanner").font(.largeTitle.bold())
            Picker("Expression", selection: $scan.expression) {
                ForEach(Expression.allCases) { Text($0.rawValue).tag($0) }
            }.pickerStyle(.segmented)
            Text(scan.expression == .relaxed ? "Your normal face, for the main 3D model."
                                             : "Use this one later to line up a teeth scan with your face.")
                .foregroundColor(.secondary)
            VStack(alignment: .leading, spacing: 8) {
                Label("Glasses off, hair back", systemImage: "eyeglasses")
                Label("Soft, even light from the front", systemImage: "sun.max")
                Label("Sound on. A voice tells you when to turn", systemImage: "speaker.wave.2")
            }
            BigButton(title: "New scan") { scan.begin() }
            if saved.isEmpty { Spacer() } else {
                Text("Saved scans").font(.headline)
                List(saved, id: \.self) { dir in
                    HStack {
                        Text(dir.lastPathComponent).font(.subheadline)
                        Spacer()
                        ShareLink(items: contents(dir)) { Image(systemName: "square.and.arrow.up") }.buttonStyle(.borderless)
                        Button { toDelete = dir } label: { Image(systemName: "trash") }.buttonStyle(.borderless).tint(.red)
                    }
                }.listStyle(.plain)
            }
        }
        .padding(20)
        .onAppear(perform: reload)
        .confirmationDialog("Delete this scan?", isPresented: Binding(get: { toDelete != nil }, set: { if !$0 { toDelete = nil } }), titleVisibility: .visible) {
            Button("Delete", role: .destructive) {
                if let d = toDelete { try? FileManager.default.removeItem(at: d) }
                reload()
            }
        }
    }

    private func reload() {
        let all = (try? FileManager.default.contentsOfDirectory(at: ScanSession.folder, includingPropertiesForKeys: nil)) ?? []
        saved = all.filter { !contents($0).isEmpty }.sorted { $0.lastPathComponent > $1.lastPathComponent }
    }
    private func contents(_ dir: URL) -> [URL] {
        ((try? FileManager.default.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil)) ?? [])
            .filter { ["ply", "obj", "stl"].contains($0.pathExtension) }
    }
}

struct CameraPreview: UIViewRepresentable {
    let session: ARSession
    func makeUIView(context: Context) -> ARSCNView {
        let v = ARSCNView()
        v.session = session
        v.scene = SCNScene()
        return v
    }
    func updateUIView(_ v: ARSCNView, context: Context) {}
}

struct CaptureView: View {
    @ObservedObject var scan: ScanSession
    private var capturing: Bool { scan.phase == .capturing }

    var body: some View {
        ZStack {
            CameraPreview(session: scan.session).ignoresSafeArea()
            VStack(spacing: 16) {
                Text(capturing ? ScanSession.steps[scan.stepIndex].show : scan.hint)
                    .font(.title.bold()).multilineTextAlignment(.center)
                    .padding(.horizontal, 20).padding(.vertical, 12)
                    .background(.black.opacity(0.65)).clipShape(RoundedRectangle(cornerRadius: 14))
                Spacer()
                if capturing {
                    ProgressView(value: scan.captureFraction).tint(accent).scaleEffect(y: 3)
                } else {
                    BigButton(title: "Start", enabled: scan.positionOK) { scan.startCapture() }
                }
                Button("Cancel") { scan.cancel() }.foregroundColor(.white).frame(minHeight: 44)
            }.padding(20)
        }
    }
}

struct ProcessingView: View {
    @ObservedObject var scan: ScanSession
    var body: some View {
        VStack(spacing: 20) {
            Text("Building your model").font(.title2.bold())
            ProgressView(value: scan.processFraction).tint(accent)
            Text("Keep the app open.").foregroundColor(.secondary)
        }.padding(40)
    }
}

struct FailedView: View {
    @ObservedObject var scan: ScanSession
    let why: String
    var body: some View {
        VStack(spacing: 20) {
            Text("That scan didn't work").font(.title2.bold())
            Text(why).multilineTextAlignment(.center)
            BigButton(title: "Try again") { scan.begin() }
            Button("Home") { scan.phase = .home }.frame(minHeight: 44)
        }.padding(30)
    }
}

struct ResultView: View {
    @ObservedObject var scan: ScanSession
    @State private var clay = false

    var body: some View {
        VStack(spacing: 14) {
            MeshView(engine: scan.engine, clay: clay)
                .clipShape(RoundedRectangle(cornerRadius: 14))
            Toggle("Plain surface, no color", isOn: $clay)
            VStack(alignment: .leading, spacing: 4) {
                Text(String(format: "Two halves of the scan agree within %.2f mm (90%% within %.2f mm)", scan.result.repeat_p50_mm, scan.result.repeat_p90_mm))
                Text("This shows how steady the scan was, not how close it is to your real face.").foregroundColor(.secondary)
                ForEach(scan.warnings, id: \.self) { Label($0, systemImage: "exclamationmark.triangle").foregroundColor(.yellow) }
            }.font(.footnote).frame(maxWidth: .infinity, alignment: .leading)
            if !scan.files.isEmpty {
                ShareLink(items: scan.files) {
                    Text("Share files").font(.headline).frame(maxWidth: .infinity, minHeight: 54)
                        .background(accent).foregroundColor(.black).clipShape(RoundedRectangle(cornerRadius: 14))
                }
            }
            HStack {
                Button("Scan again") { scan.begin() }.frame(maxWidth: .infinity, minHeight: 44)
                Button("Home") { scan.phase = .home }.frame(maxWidth: .infinity, minHeight: 44)
            }
        }.padding(20)
    }
}

struct MeshView: UIViewRepresentable {
    let engine: OpaquePointer
    let clay: Bool

    func makeUIView(context: Context) -> SCNView {
        let v = SCNView()
        v.scene = SCNScene()
        v.backgroundColor = UIColor(white: 0.1, alpha: 1)
        v.allowsCameraControl = true
        v.autoenablesDefaultLighting = true
        v.antialiasingMode = .multisampling4X
        let cam = SCNNode(); cam.camera = SCNCamera()
        cam.camera?.zNear = 10; cam.camera?.zFar = 3000; cam.camera?.fieldOfView = 35
        cam.position = SCNVector3(0, 0, 480)
        v.scene?.rootNode.addChildNode(cam); v.pointOfView = cam
        v.scene?.rootNode.addChildNode(SCNNode(geometry: geometry()))
        return v
    }

    func updateUIView(_ v: SCNView, context: Context) {
        guard let g = v.scene?.rootNode.childNodes.compactMap({ $0.geometry }).first else { return }
        // Vertex colors always multiply the material, so the plain look swaps in a copy without them.
        if clay == (g.sources(for: .color).isEmpty) { return }
        v.scene?.rootNode.childNodes.first { $0.geometry != nil }?.geometry = geometry()
    }

    private func geometry() -> SCNGeometry {
        var r = (n: 0, t: 0)
        ff_mesh_size(engine, &r.n, &r.t)
        guard r.n > 0, let p = ff_positions(engine), let nn = ff_normals(engine), let c = ff_colors(engine), let i = ff_indices(engine) else { return SCNGeometry() }
        func source(_ d: Data, _ s: SCNGeometrySource.Semantic) -> SCNGeometrySource {
            SCNGeometrySource(data: d, semantic: s, vectorCount: r.n, usesFloatComponents: true, componentsPerVector: 3, bytesPerComponent: 4, dataOffset: 0, dataStride: 12)
        }
        var sources = [source(Data(bytes: p, count: r.n * 12), .vertex), source(Data(bytes: nn, count: r.n * 12), .normal)]
        if !clay {
            // SceneKit expects linear vertex colors.
            let linear = (0..<256).map { powf(Float($0) / 255, 2.2) }
            let f = (0..<r.n * 3).map { linear[Int(c[$0])] }
            sources.append(source(f.withUnsafeBufferPointer { Data(buffer: $0) }, .color))
        }
        let e = SCNGeometryElement(data: Data(bytes: i, count: r.t * 12), primitiveType: .triangles, primitiveCount: r.t, bytesPerIndex: 4)
        let g = SCNGeometry(sources: sources, elements: [e])
        let m = SCNMaterial()
        m.isDoubleSided = true
        m.lightingModel = clay ? .blinn : .constant
        m.diffuse.contents = clay ? UIColor(white: 0.75, alpha: 1) : UIColor.white
        g.materials = [m]
        return g
    }
}
