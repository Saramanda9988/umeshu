// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "umeshu",
    platforms: [.iOS("15.0")],
    products: [.library(name: "umeshu", targets: ["umeshu"])],
    dependencies: [.package(name: "FlutterFramework", path: "../FlutterFramework")],
    targets: [.target(name: "umeshu", dependencies: [
        .product(name: "FlutterFramework", package: "FlutterFramework")
    ])]
)
