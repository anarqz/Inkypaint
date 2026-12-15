// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import Foundation
import Observation

/// The files a preparation starts from: the base game's and its 11.3.0 update's NSPs, and the console's keys.
struct GameSources: Equatable {
    var base: URL?
    var update: URL?
    var prodKeys: URL?
    var titleKeys: URL?

    var isComplete: Bool { base != nil && update != nil && prodKeys != nil }

    /// Fills in what a folder holds, the way `inkypaint.sh prepare` finds it: the NSPs by their title IDs, the keys by
    /// name, in the folder or one level down ("the rom/", "decryption keys/").
    mutating func scan(folder: URL) {
        let fm = FileManager.default
        var files: [URL] = []
        let top = (try? fm.contentsOfDirectory(at: folder, includingPropertiesForKeys: [.isDirectoryKey])) ?? []
        for url in top {
            if (try? url.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true {
                files += (try? fm.contentsOfDirectory(at: url, includingPropertiesForKeys: nil)) ?? []
            } else {
                files.append(url)
            }
        }
        for url in files { take(url) }
    }

    /// One file, wherever it fits.
    mutating func take(_ url: URL) {
        let name = url.lastPathComponent.lowercased()
        if name == "prod.keys" { prodKeys = url }
        else if name == "title.keys" { titleKeys = url }
        else if url.pathExtension.lowercased() == "nsp" {
            if name.contains(Game.updateID.lowercased()) || name.contains("[upd]") { update = url }
            else if name.contains(Game.titleID.lowercased()) || name.contains("[base]") { base = url }
        }
    }
}

/// Runs nxnative's Mac app packer and publishes its build progress.
@Observable
@MainActor
final class Preparer {
    enum Phase: Equatable {
        case idle, extracting, recompiling, installingDlc, done
        case failed(String)
    }
    private(set) var phase: Phase = .idle
    private(set) var detail = ""
    private(set) var log: [String] = []
    private(set) var started: Date?
    private(set) var installingDlc = false
    private(set) var extractFraction = 0.0
    private(set) var compileFraction = 0.0
    private var process: Process?
    private var cancelled = false
    private var retry: (URL, GameSources, GamePaths)?
    var isRunning: Bool { phase == .extracting || phase == .recompiling || phase == .installingDlc }
    var fraction: Double { phase == .extracting ? extractFraction : compileFraction }
    var percent: String? {
        guard isRunning, fraction > 0, fraction < 1 else { return nil }
        return fraction.formatted(.percent.precision(.fractionLength(1)))
    }

    func start(sources: GameSources, paths: GamePaths) {
        build(sources: sources, paths: paths, dlc: nil)
    }

    func cancel() {
        cancelled = true
        if process?.isRunning == true { process?.terminate() }
    }
    func reset() { if !isRunning { phase = .idle; installingDlc = false } }

    func installDlc(_ file: URL, sources: GameSources, paths: GamePaths) {
        retry = (file, sources, paths)
        retryDlc()
    }
    func retryDlc() {
        guard let (file, sources, paths) = retry else { return }
        build(sources: sources, paths: paths, dlc: file)
    }

    private func build(sources: GameSources, paths: GamePaths, dlc: URL?) {
        guard !isRunning else { return }
        guard let root = Bundled.source, FileManager.default.isExecutableFile(atPath: Bundled.python.path) else {
            phase = .failed("Set the nxnative source folder and Python when packaging this launcher.")
            return
        }
        installingDlc = dlc != nil
        cancelled = false
        phase = installingDlc ? .installingDlc : .extracting
        log = []
        detail = "Preparing nxnative inputs"
        extractFraction = 0
        compileFraction = 0
        started = Date()
        Task {
            do {
                let args = try self.arguments(root: root, sources: sources, paths: paths, dlc: dlc)
                try await execute(args, root: root)
                guard !cancelled else { throw CancellationError() }
                guard (try GamePaths.titleInApp(paths.managedApp)) == paths.titleID else {
                    throw Grid0Error.refused("The build did not produce a complete game app.")
                }
                detail = "Build complete"
                phase = .done
            } catch {
                phase = .failed(cancelled ? "Preparation stopped." : error.localizedDescription)
            }
            process = nil
        }
    }

    private func arguments(root: URL, sources: GameSources, paths: GamePaths, dlc: URL?) throws -> [String] {
        let fm = FileManager.default
        try fm.createDirectory(at: paths.gameDir, withIntermediateDirectories: true)
        let input: URL
        var keys: URL?
        if let package = paths.sourcePackage, dlc == nil { input = package }
        else if !sources.isComplete && dlc == nil && paths.isExtracted { input = paths.work }
        else {
            let directory = paths.buildWork.appendingPathComponent("inputs", isDirectory: true)
            try fm.createDirectory(at: directory, withIntermediateDirectories: true)
            func select(_ source: URL?, _ name: String) throws {
                let target = directory.appendingPathComponent(name)
                if let source {
                    guard fm.isReadableFile(atPath: source.path) else { throw Grid0Error.refused("Cannot read \(name).") }
                    if (try? fm.destinationOfSymbolicLink(atPath: target.path)) == source.path { return }
                    let pending = directory.appendingPathComponent(UUID().uuidString)
                    try fm.createSymbolicLink(at: pending, withDestinationURL: source)
                    defer { try? fm.removeItem(at: pending) }
                    if rename(pending.path, target.path) != 0 {
                        throw Grid0Error.refused("Could not stage \(name).")
                    }
                }
                guard fm.isReadableFile(atPath: target.path) else {
                    throw Grid0Error.refused("Choose the base NSP, the update NSP and prod.keys, or a decrypted dump.")
                }
            }
            try select(sources.base, "base.nsp")
            try select(sources.update, "update.nsp")
            try select(sources.prodKeys, "prod.keys")
            if let titleKeys = sources.titleKeys { try select(titleKeys, "title.keys") }
            if let dlc { try select(dlc, "dlc-\(dlc.lastPathComponent)") }
            input = directory
            keys = directory.appendingPathComponent("prod.keys")
        }
        var args = [root.appendingPathComponent("scripts/build_ipa_from_nsp.py").path, input.path,
                    "--title-id", paths.titleID, "--platform", "mac-app", "--progress", "json",
                    "--app-name", paths.name, "--bundle-id",
                    paths.isRaiders ? "net.grid0.inkypaint.nxnative.raiders" : "net.grid0.inkypaint.nxnative",
                    "--out", paths.managedApp.path, "--work-dir", paths.buildWork.path]
        if let keys {
            args += ["-k", keys.path]
            if !paths.isRaiders { args += ["--package", "v2752512"] }
        }
        let mods = Grid0Patches.modsFolder(paths)
        if !paths.isRaiders && Grid0Patches.installed(paths) { args += ["--grid0-mods", mods.path] }
        if ProcessInfo.processInfo.environment["INKYPAINT_NXNATIVE_SEEN"] == "1" {
            let settings = paths.buildWork.appendingPathComponent("preview.env")
            try fm.createDirectory(at: paths.buildWork, withIntermediateDirectories: true)
            try "DM_PSO_PREBUILD=0\nDM_NVN_PREFETCH=0\n".write(to: settings, atomically: true, encoding: .utf8)
            args += ["--seen-shaders", "--gpu", "none", "--no-prebake", "--env-file", settings.path]
        }
        return args
    }

    private func execute(_ args: [String], root: URL) async throws {
        let p = Process()
        p.executableURL = Bundled.python
        p.arguments = args
        p.currentDirectoryURL = root
        p.environment = Bundled.environment()
        let pipe = Pipe()
        p.standardOutput = pipe
        p.standardError = pipe
        p.standardInput = FileHandle.nullDevice
        process = p
        let reader = pipe.fileHandleForReading
        let output = Task.detached { [weak self] in
            var pending = Data()
            while true {
                let chunk = reader.availableData
                if chunk.isEmpty { break }
                pending.append(chunk)
                while let end = pending.firstIndex(of: 10) {
                    let line = String(decoding: pending[..<end], as: UTF8.self)
                    pending.removeSubrange(...end)
                    await self?.consume(line)
                }
            }
            if !pending.isEmpty { await self?.consume(String(decoding: pending, as: UTF8.self)) }
        }
        let status: Int32
        do {
            status = try await withCheckedThrowingContinuation { continuation in
                p.terminationHandler = { continuation.resume(returning: $0.terminationStatus) }
                do { try p.run() }
                catch {
                    p.terminationHandler = nil
                    continuation.resume(throwing: error)
                }
            }
        } catch {
            try? pipe.fileHandleForWriting.close()
            await output.value
            throw error
        }
        await output.value
        guard status == 0 else {
            throw Grid0Error.refused(log.last(where: { $0.contains("[RED]") }) ?? "nxnative exited with status \(status).")
        }
    }

    private func consume(_ line: String) {
        let json = (try? JSONSerialization.jsonObject(with: Data(line.utf8))) as? [String: Any]
        let event = json?["ev"] as? String
        let label = json?["name"] as? String ?? ""
        let step = json?["step"] as? String ?? ""
        if event == "stage" || event == "progress" {
            if ["rewrite", "shader split", "Mac shaders", "Mac host", "Mac app"].contains(label) && !installingDlc {
                phase = .recompiling
            }
            detail = [label, step].filter { !$0.isEmpty }.joined(separator: " · ")
            if let done = json?["done"] as? Double, let total = json?["total"] as? Double, total > 0 {
                if phase == .extracting { extractFraction = min(1, done / total) }
                else { compileFraction = min(1, done / total) }
            }
        }
        log.append(json?["text"] as? String ?? json?["message"] as? String ?? line)
        if log.count > 600 { log.removeFirst(log.count - 600) }
    }
}
