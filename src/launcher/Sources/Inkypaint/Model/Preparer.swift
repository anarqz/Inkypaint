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

/// Extracts the game with its update and recompiles it, by running the app's runtime as `inkypaint.sh prepare`
/// does, and follows its progress from what it prints.
@Observable
@MainActor
final class Preparer {
    enum Phase: Equatable {
        case idle, extracting, recompiling, installingDlc, done
        case failed(String)
    }

    private(set) var phase: Phase = .idle
    private(set) var extractFraction = 0.0
    private(set) var compileFraction = 0.0
    private var functionProgress = false
    private(set) var detail = ""
    private(set) var log: [String] = []
    private(set) var started: Date?
    private var process: Process?
    private var cancelled = false
    private(set) var installingDlc = false
    private var dlcArgs: [String] = []
    private var dlcPaths: GamePaths?

    var isRunning: Bool { phase == .extracting || phase == .recompiling || phase == .installingDlc }
    /// The whole job: extraction is the first quarter, the recompile the rest (on an M2 it takes about 30 minutes).
    var fraction: Double {
        switch phase {
        case .extracting: return extractFraction
        case .recompiling: return compileFraction
        case .done: return 1
        default: return 0
        }
    }
    var percent: String? {
        guard isRunning, fraction > 0, fraction < 1 else { return nil }
        return (floor(fraction * 10000) / 10000).formatted(.percent.precision(.fractionLength(2)))
    }

    /// Parallel compiles. The recompiler holds its compiles to a memory budget (half of the memory less 1 GB), so the
    /// count only bounds how many small compiles run at once: four on an 8 GB Mac, else one for each 768 MB past
    /// 2 GB, up to one for each core.
    static var jobs: Int {
        let gb = Int(ProcessInfo.processInfo.physicalMemory >> 30)
        let cores = max(2, ProcessInfo.processInfo.activeProcessorCount)
        if gb <= 8 { return min(4, cores) }
        return max(2, min(cores, (gb - 2) * 1024 / 768))
    }

    func start(sources: GameSources, paths: GamePaths, recompileOnly: Bool = false, optimization: Int = 3,
               profileTiers: Bool = false, branchProfiles: Bool = true) {
        guard !isRunning else { return }
        guard let runtime = Bundled.runtime else {
            phase = .failed(L("This copy of inkypaint doesn't contain the runtime. Build the app with ./inkypaint.sh launcher."))
            return
        }
        cancelled = false
        installingDlc = false
        log = []
        started = Date()
        extractFraction = 0
        compileFraction = 0
        functionProgress = false
        Task { await run(runtime: runtime, sources: sources, paths: paths, recompileOnly: recompileOnly,
                         optimization: min(3, max(0, optimization))) }
    }

    func cancel() {
        cancelled = true
        process?.terminate()
    }

    func reset() {
        if !isRunning { phase = .idle; installingDlc = false }
    }

    func installDlc(_ file: URL, sources: GameSources, paths: GamePaths) {
        guard !isRunning else { return }
        installingDlc = true
        dlcArgs = []
        guard paths.isPrepared, Bundled.runtime != nil else {
            phase = .failed(L("Prepare the base game and install the runtime first."))
            return
        }
        dlcPaths = paths
        dlcArgs = ["--data", paths.data.path, "--install-dlc", file.path, "--outdir", paths.recompiled.path]
        if let keys = sources.prodKeys { dlcArgs += ["--keys", keys.path] }
        if let keys = sources.titleKeys { dlcArgs += ["--title-keys", keys.path] }
        retryDlc()
    }

    func retryDlc() {
        guard !isRunning, !dlcArgs.isEmpty, let paths = dlcPaths, let runtime = Bundled.runtime else { return }
        cancelled = false
        log = []
        started = Date()
        extractFraction = 0
        compileFraction = 0
        functionProgress = false
        phase = .installingDlc
        detail = L("Installing optional DLC; the base game is kept")
        let args = dlcArgs
        Task {
            do {
                try await execute(runtime, args)
                extractFraction = 1
                compileFraction = 1
                phase = paths.isPrepared ? .done : .failed(L("The base game is no longer available."))
                detail = L("DLC installed")
            } catch {
                phase = .failed(cancelled ? L("DLC installation stopped.") : error.localizedDescription)
            }
            process = nil
        }
    }

    private func run(runtime: URL, sources: GameSources, paths original: GamePaths, recompileOnly: Bool,
                     optimization: Int) async {
        var paths = original
        if recompileOnly && !paths.isExtracted && paths.isPrepared {
            paths.sourceFolder = paths.gameDir.appendingPathComponent("\(paths.titleID)_data", isDirectory: true)
        }
        let data = paths.data.path
        do {
            try FileManager.default.createDirectory(at: paths.data, withIntermediateDirectories: true)
            if paths.isExtracted {
                append("Already extracted: \(paths.work.abbreviatedPath)")
                extractFraction = 1
            } else {
                if recompileOnly {
                    phase = .failed(L("The extracted game is missing. Set up the game again from the Files page."))
                    return
                }
                phase = .extracting
                detail = L("Reading the game")
                var args: [String]
                if paths.isRaiders {
                    guard let package = paths.sourcePackage else {
                        phase = .failed(L("Choose a decrypted Raiders folder or NUP file first."))
                        return
                    }
                    args = ["--data", data, "-x", package.path]
                } else {
                    guard let base = sources.base, let update = sources.update, let keys = sources.prodKeys else {
                        phase = .failed(L("Choose the game, its update and your prod.keys first."))
                        return
                    }
                    args = ["--data", data, "-x", base.path, "--update", update.path, "--keys", keys.path]
                    if let titleKeys = sources.titleKeys { args += ["--title-keys", titleKeys.path] }
                }
                args += ["--out", paths.work.path]
                try await execute(runtime, args)
            }
            phase = .recompiling
            detail = L("Translating the game for Apple silicon")
            let target = paths.gameDir.resolvingSymlinksInPath()
            // not only a prepared game's: a stopped recompile deleted the old code, and the game is made there again
            let outdir = target.lastPathComponent == paths.titleID ? target.deletingLastPathComponent() : paths.recompiled
            // -O <optimization>: LLVM's level for the game's code, which the player picks on the Files page. The
            // runtime's own JIT keeps its level from the game's ini (optimization_level, 2 by default), which only an
            // AOT pack built from the game's JIT cache needs to match. A game that is made already keeps its code
            // until it is prepared again: the level is part of what the module records
            var args = ["--data", data, "-r", paths.work.path, "--outdir", outdir.path,
                        "--runtime", runtime.path, "--jobs", String(Self.jobs), "-O", String(optimization)]
            // the functions a measured layout profile ranks first at O2 and the rest at O1, which ends the recompile sooner
            if profileTiers { args.append("--aot_profile_tiers=1") }
            // the branch counts that match this build, unless the player turns the weights off
            if !branchProfiles { args.append("--ir_branch_profile=off") }
            try await execute(runtime, args, expectedTitle: paths.titleID)
            compileFraction = 1
            phase = paths.isPrepared ? .done : .failed(L("The recompile ended without making the game. See the details."))
            if phase == .done { detail = L("Done") }
        } catch {
            phase = .failed(cancelled ? L("Stopped. Preparing again picks up where it stopped.") : error.localizedDescription)
        }
        process = nil
    }

    struct Failure: LocalizedError {
        let status: Int32
        let last: String
        var errorDescription: String? {
            last.isEmpty ? L("The runtime stopped with status %1.", status) : last
        }
    }

    /// Runs the runtime with args, reading its output as it comes; throws when it fails.
    private func execute(_ runtime: URL, _ args: [String], expectedTitle: String? = nil) async throws {
        let p = Process()
        p.executableURL = runtime
        p.arguments = args
        p.environment = Bundled.environment(extra: expectedTitle.map { ["INKYPAINT_EXPECT_TITLE": $0] } ?? [:])
        let pipe = Pipe()
        p.standardOutput = pipe
        p.standardError = pipe
        process = p
        append("$ scarletnx " + args.joined(separator: " "))

        let status: Int32 = try await withCheckedThrowingContinuation { cont in
            pipe.fileHandleForReading.readabilityHandler = { [weak self] handle in
                let chunk = handle.availableData
                guard !chunk.isEmpty, let text = String(data: chunk, encoding: .utf8) else { return }
                Task { @MainActor in self?.consume(text) }
            }
            p.terminationHandler = { proc in
                pipe.fileHandleForReading.readabilityHandler = nil
                cont.resume(returning: proc.terminationStatus)
            }
            do { try p.run() } catch {
                pipe.fileHandleForReading.readabilityHandler = nil
                cont.resume(throwing: error)
            }
        }
        try await Task.sleep(for: .milliseconds(100)) // the last output lands
        if status != 0 || cancelled {
            let last = log.last(where: { $0.lowercased().contains("error") || $0.lowercased().contains("cannot") }) ?? ""
            throw Failure(status: status, last: last)
        }
    }

    private var partial = ""
    /// The runtime's output in rows: "\r" ends the extraction's progress rows, which rewrite one line in a terminal.
    private func consume(_ text: String) {
        partial += text
        var rows = partial.components(separatedBy: CharacterSet(charactersIn: "\r\n"))
        partial = rows.removeLast()
        for row in rows where !row.trimmingCharacters(in: .whitespaces).isEmpty { parse(row) }
    }

    private func parse(_ row: String) {
        let t = row.trimmingCharacters(in: .whitespaces)
        // "extracted 1229 of 3164 MB (38%)"
        if t.hasPrefix("extracted "), let n = numbers(t), n.count >= 2, n[1] > 0 {
            extractFraction = min(1, Double(n[0]) / Double(n[1]))
            detail = L("Extracted %1 of %2 MB", n[0], n[1])
            if log.last?.hasPrefix("  extracted ") == true { log[log.count - 1] = row; return }
        } else if t.hasPrefix("completed functions "), let n = numbers(t), n.count >= 2, n[1] > 0 {
            functionProgress = true
            compileFraction = min(1, Double(n[0]) / Double(n[1]))
            detail = compileFraction == 1 ? L("Completed %1 of %2 functions. Finishing the recompile.", n[0], n[1])
                : L("Completed %1 of %2 functions", n[0], n[1])
        // Older runtimes report only completed blocks.
        } else if !functionProgress, t.hasPrefix("compiled block "), let n = numbers(t), n.count >= 2, n[1] > 0 {
            compileFraction = min(1, Double(n[0]) / Double(n[1]))
            detail = compileFraction == 1 ? L("Finishing the recompile") : L("Compiled %1 of %2 blocks", n[0], n[1])
        } else if t.hasPrefix("Recompiling ") {
            detail = L("Translating the game for Apple silicon")
        } else if t.hasPrefix("Built ") {
            detail = L("Verifying the output")
        }
        append(row)
    }

    private func append(_ row: String) {
        log.append(row)
        if log.count > 400 { log.removeFirst(log.count - 400) }
    }

    /// The whole numbers in a row, in order.
    private func numbers(_ s: String) -> [Int]? {
        var out: [Int] = []
        var digits = ""
        for c in s {
            if c.isASCII, c.isNumber { digits.append(c) }
            else if !digits.isEmpty { out.append(Int(digits) ?? 0); digits = "" }
        }
        if !digits.isEmpty { out.append(Int(digits) ?? 0) }
        return out.isEmpty ? nil : out
    }
}
