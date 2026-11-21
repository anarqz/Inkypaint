// swift-tools-version: 6.0
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
//
// Build this launcher with scripts/package_inkypaint_launcher.sh.
import PackageDescription

let package = Package(
    name: "InkypaintLauncher",
    platforms: [.macOS("26.0")],
    targets: [
        .target(name: "LauncherShortcuts", path: "Shortcuts", publicHeadersPath: "include"),
        .executableTarget(
            name: "Inkypaint",
            dependencies: ["LauncherShortcuts"],
            path: "Sources/Inkypaint",
            swiftSettings: [.swiftLanguageMode(.v5)]
        )
    ],
    cxxLanguageStandard: .cxx17
)
