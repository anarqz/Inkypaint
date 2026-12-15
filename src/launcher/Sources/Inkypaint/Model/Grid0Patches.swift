// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import CryptoKit
import Foundation
import Observation

/// Installs LinkSol's signed patch set under the existing managed mod prefix, so prepared games
/// and their build stamps continue to work across the rename.
@Observable
@MainActor
final class Grid0Patches {
    enum Status: Equatable {
        case unknown, checking
        case current(String)          // the release's tag
        case failed(String)
    }

    private(set) var status: Status = .unknown
    /// Files were added, replaced or removed since the last recompile (kept across launches)
    private(set) var changed = UserDefaults.standard.bool(forKey: "grid0PatchesChanged")
    private func setChanged(_ on: Bool) {
        changed = on
        UserDefaults.standard.set(on, forKey: "grid0PatchesChanged")
    }

    private static let base = URL(string: "https://linksol.doughston.dev/linksolplus/patches/")!
    private static let signingKey = "QyKjQfUI/DrycGMdWCEmrCYc0kGRvz+1ZPOmjsZnWG0="
    private static let prefix = "grid0plus-"

    struct Entry {
        let category: String
        let path: String
        let sha256: String
    }

    static func modsFolder(_ paths: GamePaths) -> URL {
        paths.gameDir.appendingPathComponent("\(paths.titleID)_data/mods", isDirectory: true)
    }
    private static func file(_ paths: GamePaths, _ entry: Entry) -> URL {
        modsFolder(paths).appendingPathComponent("\(prefix)\(entry.category)/\(entry.path)")
    }
    /// Whether any patch is installed
    static func installed(_ paths: GamePaths) -> Bool {
        let mods = (try? FileManager.default.contentsOfDirectory(atPath: modsFolder(paths).path)) ?? []
        return mods.contains { $0.hasPrefix(prefix) }
    }
    /// Whether nxnative applied the Grid0+ executable patches.
    static func compiledIn(_ paths: GamePaths) -> Bool {
        ((try? String(contentsOf: paths.fixups, encoding: .utf8)) ?? "")
            .components(separatedBy: .newlines).contains("# GRID0_ACCOUNT\t1")
    }
    /// The game must be recompiled before the patches count
    func needsRecompile(_ paths: GamePaths) -> Bool {
        Self.installed(paths) && (changed || !Self.compiledIn(paths))
    }
    func recompiled() { setChanged(false) }

    /// Brings the patches up to date with the newest release
    func update(_ paths: GamePaths) async {
        guard !paths.isRaiders else {
            status = .failed("This patch release supports Splatoon 3 only.")
            return
        }
        guard status != .checking else { return }
        status = .checking
        do {
            let (tag, entries) = try await manifest(paths)
            let fm = FileManager.default
            var downloaded: [(Entry, Data)] = []
            for e in entries where (try? Data(contentsOf: Self.file(paths, e))).map(Self.sha256) != e.sha256 {
                let data = try await get(Self.base.appendingPathComponent("files").appendingPathComponent(e.sha256))
                guard Self.sha256(data) == e.sha256 else {
                    throw Grid0Error.refused("\(e.path) does not match the signed manifest.")
                }
                downloaded.append((e, data))
            }
            // nothing is written until every file has checked out
            if !downloaded.isEmpty { setChanged(true) }
            for (e, data) in downloaded {
                let url = Self.file(paths, e)
                try fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
                try data.write(to: url, options: .atomic)
            }
            let wanted = Set(entries.map { Self.prefix + $0.category })
            for mod in (try? fm.contentsOfDirectory(atPath: Self.modsFolder(paths).path)) ?? []
            where mod.hasPrefix(Self.prefix) && !wanted.contains(mod) {
                setChanged(true)
                try fm.removeItem(at: Self.modsFolder(paths).appendingPathComponent(mod))
            }
            status = .current(tag)
        } catch {
            status = .failed(error.localizedDescription)
        }
    }

    private static func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private func get(_ url: URL) async throws -> Data {
        var request = URLRequest(url: url, timeoutInterval: 30)
        request.setValue("inkypaint", forHTTPHeaderField: "User-Agent")
        let (data, response) = try await URLSession.shared.data(for: request)
        guard (response as? HTTPURLResponse)?.statusCode == 200 else {
            throw Grid0Error.unreachable("The patch server answered \((response as? HTTPURLResponse)?.statusCode ?? 0)")
        }
        return data
    }

    private func manifest(_ paths: GamePaths) async throws -> (String, [Entry]) {
        async let rawManifest = get(Self.base.appendingPathComponent("manifest.json"))
        async let rawSignature = get(Self.base.appendingPathComponent("manifest.json.sig"))
        let (data, sigData) = try await (rawManifest, rawSignature)
        guard let keyData = Data(base64Encoded: Self.signingKey),
              let signature = Data(base64Encoded: String(decoding: sigData, as: UTF8.self)
                .trimmingCharacters(in: .whitespacesAndNewlines)),
              try Curve25519.Signing.PublicKey(rawRepresentation: keyData).isValidSignature(signature, for: data)
        else { throw Grid0Error.refused("The LinkSol manifest signature could not be verified.") }

        guard let root = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              let serial = root["serial"] as? Int, serial > 0
        else { throw Grid0Error.refused("The LinkSol manifest has no valid serial.") }

        let safePatch = #/^exefs_patches\/([A-Za-z0-9_-][A-Za-z0-9_.-]*)\/([A-Fa-f0-9]+)\.ips$/#
        let sha256 = #/[a-f0-9]{64}/#
        let build = Grid0.gameBuild
        let title = paths.titleID.uppercased()
        var entries: [Entry] = []
        var destinations: Set<String> = []
        func append(_ category: String, _ path: String, _ sha: String?) throws {
            guard let sha, sha.wholeMatch(of: sha256) != nil,
                  destinations.insert("\(category)/\(path)".lowercased()).inserted
            else { throw Grid0Error.refused("The LinkSol manifest contains an invalid or duplicate file.") }
            entries.append(Entry(category: category, path: path, sha256: sha))
        }

        for patch in root["patches"] as? [[String: Any]] ?? []
        where (patch["targets"] as? [String])?.contains("emulator") == true {
            if let target = patch["title_id"] as? String, !target.isEmpty, target.uppercased() != title { continue }
            guard let dest = patch["dest"] as? String, let match = dest.wholeMatch(of: safePatch)
            else { throw Grid0Error.refused("The LinkSol manifest contains an invalid patch path.") }
            if match.2.uppercased() == build {
                try append(String(match.1), "exefs/\(build).ips", patch["sha256"] as? String)
            }
        }
        guard !entries.isEmpty else { throw Grid0Error.refused("The LinkSol manifest has no patches for 11.3.0.") }

        for mod in root["mods"] as? [[String: Any]] ?? []
        where (mod["targets"] as? [String])?.contains("emulator") == true {
            guard (mod["title_id"] as? String)?.uppercased() == title else { continue }
            if let builds = mod["build_ids"] as? [String], !builds.isEmpty,
               !builds.contains(where: { $0.uppercased() == build }) { continue }
            guard let id = mod["id"] as? String, id.wholeMatch(of: #/[A-Za-z0-9_-]+/#) != nil
            else { throw Grid0Error.refused("The LinkSol manifest contains an invalid mod name.") }
            for file in mod["files"] as? [[String: Any]] ?? [] {
                guard let dest = file["dest"] as? String, dest.count <= 240,
                      dest.wholeMatch(of: #/(?:romfs|exefs)\/[A-Za-z0-9_. -]+(?:\/[A-Za-z0-9_. -]+)*/#) != nil,
                      !dest.split(separator: "/").contains(where: { $0.hasPrefix(".") || $0.hasSuffix(".") || $0.hasSuffix(" ") })
                else { throw Grid0Error.refused("The LinkSol manifest contains an invalid mod path.") }
                try append(id, dest, file["sha256"] as? String)
            }
        }
        return ("patches-\(serial)", entries)
    }
}
