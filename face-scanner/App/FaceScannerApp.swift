import ARKit
import SwiftUI

@main
struct FaceScannerApp: App {
    @StateObject private var scan = ScanSession()

    var body: some Scene {
        WindowGroup {
            Group {
                if !ARFaceTrackingConfiguration.isSupported {
                    Text("This app needs an iPhone with Face ID.").padding()
                } else {
                    switch scan.phase {
                    case .home: HomeView(scan: scan)
                    case .positioning, .capturing: CaptureView(scan: scan)
                    case .processing: ProcessingView(scan: scan)
                    case .done: ResultView(scan: scan)
                    case .failed(let why): FailedView(scan: scan, why: why)
                    }
                }
            }
            .preferredColorScheme(.dark)
        }
    }
}
