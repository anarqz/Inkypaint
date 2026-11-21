// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
// BCAT manifest and digest validation adapted from Inkypaint's Grid0+ backend
// and GRID0-Citrosis (Copyright 2026 citron Emulator Project).
import CryptoKit
import Foundation

enum Grid0Delivery {
    private struct Manifest: Decodable {
        struct Directory: Decodable {
            struct Entry: Decodable { let name: String; let sha256: String }
            let name: String
            let files: [Entry]
        }
        let directories: [Directory]
    }

    private static func validName(_ name: String) -> Bool {
        name != "." && name != ".." &&
            name.range(of: #"\A[A-Za-z0-9_.-]{1,31}\z"#, options: .regularExpression) != nil
    }

    private static func digest(_ bytes: Data) -> String {
        SHA256.hash(data: bytes).map { String(format: "%02x", $0) }.joined()
    }

    static func sync(title: String, cache: URL, session: Grid0Session) async throws {
        let endpoint = "/emulator/v1/bcat/\(title.lowercased())"
        let response = try await session.call("GET", endpoint)
        guard response.status == 200 else { throw Grid0Error.refused("BCAT manifest unavailable.") }
        let manifest = try JSONDecoder().decode(Manifest.self, from: response.body)
        var directories = Set<String>()
        guard manifest.directories.count <= 64, manifest.directories.allSatisfy({ directory in
            var files = Set<String>()
            return validName(directory.name) && directories.insert(directory.name.lowercased()).inserted &&
                directory.files.count <= 4096 && directory.files.allSatisfy {
                validName($0.name) && files.insert($0.name.lowercased()).inserted &&
                $0.sha256.range(of: #"\A[a-f0-9]{64}\z"#, options: .regularExpression) != nil
            }
        }) else { throw Grid0Error.badAnswer }

        let fm = FileManager.default
        try fm.createDirectory(at: cache, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        let root = try cache.resourceValues(forKeys: [.isSymbolicLinkKey, .isDirectoryKey])
        guard root.isSymbolicLink == false, root.isDirectory == true else { throw Grid0Error.badAnswer }
        var failed = false
        for directory in manifest.directories {
            let folder = cache.appendingPathComponent(directory.name, isDirectory: true)
            try fm.createDirectory(at: folder, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
            let attrs = try folder.resourceValues(forKeys: [.isSymbolicLinkKey, .isDirectoryKey])
            guard attrs.isSymbolicLink == false, attrs.isDirectory == true else { throw Grid0Error.badAnswer }
            for file in directory.files {
                try Task.checkCancellation()
                let destination = folder.appendingPathComponent(file.name)
                if let attrs = try? destination.resourceValues(forKeys: [.isSymbolicLinkKey, .isRegularFileKey]),
                   attrs.isSymbolicLink == false, attrs.isRegularFile == true,
                   let previous = try? Data(contentsOf: destination, options: [.mappedIfSafe]),
                   digest(previous) == file.sha256 { continue }
                do {
                    let r = try await session.call("GET", "\(endpoint)/\(directory.name)/\(file.name)")
                    guard r.status == 200, digest(r.body) == file.sha256 else { throw Grid0Error.badAnswer }
                    try r.body.write(to: destination, options: .atomic)
                } catch { failed = true }
            }
        }
        if failed { throw Grid0Error.refused("Some BCAT files could not be refreshed.") }
    }
}
