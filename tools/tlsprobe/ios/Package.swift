// swift-tools-version:5.10
// TLS capability probe for iOS (simulator or device) and macOS. Not part of the app.
import PackageDescription

let package = Package(
    name: "TLSProbe",
    platforms: [.iOS(.v16), .macOS(.v13)],
    targets: [
        .testTarget(name: "TLSProbeTests", path: "Tests/TLSProbeTests"),
    ]
)
