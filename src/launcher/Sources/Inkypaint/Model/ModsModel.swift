// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import Foundation
import Observation

/// The game's mods on disk, as the runtime reads them (src/common/utilities/mods.c): each a folder of
/// <game>_data/mods/, with a romfs/ laid over the game's files when it starts, and an exefs/ (replacement modules or
/// .ips/.pchtxt patches) that only a recompile puts into the game's code. The Qt launcher's modfiles.cpp.
enum ModFiles {
    private static var fm: FileManager { .default }

    /// strcmp's order, which the runtime sorts by
    private static func byBytes(_ a: String, _ b: String) -> Bool { Array(a.utf8).lexicographicallyPrecedes(Array(b.utf8)) }
    private static func entries(_ folder: URL) -> [String] { (try? fm.contentsOfDirectory(atPath: folder.path)) ?? [] }
    private static func isLink(_ url: URL) -> Bool {
        (try? fm.attributesOfItem(atPath: url.path)[.type] as? FileAttributeType) == .typeSymbolicLink
    }
    private static func isDir(_ url: URL) -> Bool {
        var dir: ObjCBool = false
        return fm.fileExists(atPath: url.path, isDirectory: &dir) && dir.boolValue && !isLink(url)
    }
    private static func isFile(_ url: URL) -> Bool {
        var dir: ObjCBool = false
        return fm.fileExists(atPath: url.path, isDirectory: &dir) && !dir.boolValue
    }
    /// snx_mods_exefs_file: a module of the program (rtld, main, sdk, subsdk<n>) or main.npdm
    private static func exefsFile(_ name: String) -> Bool {
        if ["rtld", "main", "sdk", "main.npdm"].contains(name) { return true }
        guard name.hasPrefix("subsdk"), name.count > 6 else { return false }
        return name.dropFirst(6).allSatisfy { $0.isASCII && $0.isNumber }
    }
    private static func patchFile(_ name: String) -> Bool {
        let lower = name.lowercased()
        return !name.hasPrefix(".") && (lower.hasSuffix(".ips") || lower.hasSuffix(".pchtxt"))
    }

    /// The mods in folder, sorted as the runtime lays them: no files, hidden folders or links
    static func list(_ folder: URL) -> [String] {
        entries(folder).filter { !$0.hasPrefix(".") && isDir(folder.appendingPathComponent($0)) }.sorted(by: byBytes)
    }
    static func isOff(_ off: String, _ name: String) -> Bool { off.split(separator: "/", omittingEmptySubsequences: false).contains { $0 == name } }
    static func setOff(_ off: String, _ name: String, _ isOff: Bool) -> String {
        var names = off.split(separator: "/").map(String.init).filter { $0 != name }
        if isOff { names.append(name) }
        return names.joined(separator: "/")
    }
    private static func sdCompanions(_ root: URL, within boundary: URL) -> [URL] {
        let contents = root.deletingLastPathComponent(), atmosphere = root.deletingLastPathComponent().deletingLastPathComponent()
        let base: URL
        if contents.lastPathComponent.lowercased() == "contents" && atmosphere.lastPathComponent.lowercased() == "atmosphere" {
            base = atmosphere.deletingLastPathComponent()
        } else if isDir(root.appendingPathComponent("flexlion3")) { base = root }
        else { return [] }
        let limit = boundary.standardizedFileURL.path
        guard base.path != "/", base.path == limit || base.path.hasPrefix(limit + "/") else { return [] }
        let excluded = ["atmosphere", "contents", "romfs", "exefs", "sdmc", "nintendo", "__macosx"]
        return entries(base).filter { !$0.hasPrefix(".") && !excluded.contains($0.lowercased()) && isDir(base.appendingPathComponent($0)) }.map { base.appendingPathComponent($0) }
    }
    static func hasSdmc(_ mod: URL) -> Bool { isDir(mod.appendingPathComponent("sdmc")) }
    static func hasRomfs(_ mod: URL) -> Bool { isDir(mod.appendingPathComponent("romfs")) }
    static func hasCode(_ mod: URL) -> Bool {
        let exefs = mod.appendingPathComponent("exefs")
        guard isDir(exefs) else { return false }
        return entries(exefs).contains { (exefsFile($0) || patchFile($0)) && isFile(exefs.appendingPathComponent($0)) }
    }

    /// snx_mods_stamp's value for the mods played: 16 hex digits, "" when none changes the code. The recompile writes
    /// it into the game's <id>.abi after " mods ", so a difference means the code mods changed since
    static func stamp(_ folder: URL, off: String) -> String {
        let exefs = list(folder).filter { !isOff(off, $0) }.map { folder.appendingPathComponent($0).appendingPathComponent("exefs") }
            .filter(isDir)
        var files: [(name: String, path: URL)] = []
        for dir in exefs {
            for name in entries(dir) where exefsFile(name) && isFile(dir.appendingPathComponent(name)) {
                if let at = files.firstIndex(where: { $0.name == name }) { files[at].path = dir.appendingPathComponent(name) }
                else { files.append((name, dir.appendingPathComponent(name))) }
            }
        }
        files.sort { byBytes($0.name, $1.name) }
        var h: UInt64 = 0xcbf29ce484222325
        var count = 0
        func hash(_ bytes: some Sequence<UInt8>) { for b in bytes { h = (h ^ UInt64(b)) &* 0x100000001b3 } }
        func hashFile(_ name: String, _ path: URL) {
            let data = (try? Data(contentsOf: path)) ?? Data()
            hash(Array(name.utf8) + [0])
            hash((0..<8).map { UInt8(truncatingIfNeeded: UInt64(data.count) >> (8 * UInt64($0))) })
            hash(data)
            count += 1
        }
        for f in files { hashFile(f.name, f.path) }
        for dir in exefs {
            for name in entries(dir).sorted(by: byBytes) where patchFile(name) && isFile(dir.appendingPathComponent(name)) {
                hashFile(name, dir.appendingPathComponent(name))
            }
        }
        return count > 0 ? String(format: "%016llx", h) : ""
    }
    /// The stamp the game was last recompiled with ("" for none)
    static func recorded(_ abi: URL) -> String {
        guard let text = try? String(contentsOf: abi, encoding: .utf8), let at = text.range(of: " mods ") else { return "" }
        let end = text.range(of: "\nmade ", options: .backwards)?.lowerBound ?? text.endIndex
        return at.upperBound <= end ? String(text[at.upperBound..<end]) : ""
    }

    /// Where a download keeps its mods: every folder under base that holds a romfs/ or an exefs/ (the folder itself,
    /// ModName/romfs, atmosphere/contents/<title ID>/romfs...), shallowest first, none inside another
    static func roots(_ base: URL) -> [URL] {
        if ["romfs", "exefs", "sdmc"].contains(base.lastPathComponent.lowercased()), isDir(base) { return [base.deletingLastPathComponent()] }
        var found: [URL] = [], queue: [(URL, Int)] = [(base, 0)], i = 0
        while i < queue.count && i < 4096 {
            let (dir, depth) = queue[i]
            i += 1
            let children = entries(dir).sorted(by: byBytes)
            if children.contains(where: { ["romfs", "exefs", "sdmc"].contains($0.lowercased()) && isDir(dir.appendingPathComponent($0)) }) {
                found.append(dir)
                continue
            }
            guard depth < 16 else { continue }
            for c in children where c != "__MACOSX" && !c.hasPrefix(".") && isDir(dir.appendingPathComponent(c)) {
                queue.append((dir.appendingPathComponent(c), depth + 1))
            }
        }
        return found
    }
    /// A mod's folder name from a download's: no separators, no leading dot, a title ID folder replaced by fallback,
    /// and unused in folder
    static func freeName(_ folder: URL, wanted: String, fallback: String) -> String {
        var name = wanted
        let isTitleId = name.count == 16 && name.allSatisfy(\.isHexDigit)
        if isTitleId || ["romfs", "contents", "atmosphere"].contains(name.lowercased()) { name = fallback }
        name = String(name.map { "/\\:*?\"<>|".contains($0) ? "-" : $0 })
        while name.hasPrefix(".") { name.removeFirst() }
        name = name.trimmingCharacters(in: .whitespaces)
        if name.isEmpty { name = "Mod" }
        var free = name, n = 2
        while fm.fileExists(atPath: folder.appendingPathComponent(free).path) { free = "\(name) \(n)"; n += 1 }
        return free
    }
    /// Promote a single nested installed payload without deleting its wrapper or overwriting files.
    static func normalizeInstalled(_ mod: URL) -> String? {
        let payloads = hasRomfs(mod) || hasCode(mod) || hasSdmc(mod) ? [mod] : roots(mod)
        guard payloads.count == 1 else { return L("No usable romfs/exefs at %1. Re-add the original folder or archive.", mod.path) }
        let root = payloads[0].standardizedFileURL, base = mod.standardizedFileURL
        guard root.path == base.path || root.path.hasPrefix(base.path + "/") else { return L("The mod payload is outside its installed folder.") }
        let companions = sdCompanions(root, within: base)
        do {
            for part in entries(root) where ["romfs", "exefs", "sdmc"].contains(part.lowercased()) {
                let source = root.appendingPathComponent(part), target = base.appendingPathComponent(part.lowercased())
                if source.path == target.path || FileManager.default.fileExists(atPath: target.path) { continue }
                guard isDir(source) else { return L("The mod payload is a link. Add the original folder instead.") }
                try FileManager.default.moveItem(at: source, to: target)
            }
            for companion in companions {
                let sd = base.appendingPathComponent("sdmc"), target = sd.appendingPathComponent(companion.lastPathComponent)
                try fm.createDirectory(at: sd, withIntermediateDirectories: true)
                guard !fm.fileExists(atPath: target.path) else { return L("Duplicate SD companion folder: %1.", target.path) }
                try fm.moveItem(at: companion, to: target)
            }
        } catch { return L("Couldn't normalize mod folders: %1", error.localizedDescription) }
        return hasRomfs(mod) || hasCode(mod) || hasSdmc(mod) ? nil : L("No supported files at %1.", mod.path)
    }

    private static func copyPayload(_ source: URL, _ destination: URL) throws {
        let from = source.resolvingSymlinksInPath().standardizedFileURL.path
        let to = destination.resolvingSymlinksInPath().standardizedFileURL.path
        guard isDir(source), from != to, !to.hasPrefix(from + "/") else {
            throw NSError(domain: "Inkypaint.Mods", code: 2, userInfo: [NSLocalizedDescriptionKey: L("The mod source is a link or contains the installation folder. Add the original bundle from another folder.")])
        }
        try fm.copyItem(at: source, to: destination)
    }

    /// Copies root's romfs/ and exefs/ (whatever their case) into the new mod folder to, through a hidden folder
    /// renamed at the end, so the runtime never sees half a mod
    static func install(_ root: URL, to: URL, packageBase: URL? = nil) throws {
        let boundary = packageBase ?? root
        let onePart = ["romfs", "exefs", "sdmc"].contains(boundary.lastPathComponent.lowercased()) && boundary.deletingLastPathComponent().standardizedFileURL == root.standardizedFileURL
        let staging = to.deletingLastPathComponent().appendingPathComponent(".installing-\(to.lastPathComponent)")
        try? fm.removeItem(at: staging)
        do {
            try fm.createDirectory(at: staging, withIntermediateDirectories: true)
            for part in entries(root) where ["romfs", "exefs", "sdmc"].contains(part.lowercased()) {
                if onePart && root.appendingPathComponent(part).standardizedFileURL != boundary.standardizedFileURL { continue }
                try copyPayload(root.appendingPathComponent(part), staging.appendingPathComponent(part.lowercased()))
            }
            for companion in sdCompanions(root, within: boundary) {
                let sd = staging.appendingPathComponent("sdmc")
                try fm.createDirectory(at: sd, withIntermediateDirectories: true)
                try copyPayload(companion, sd.appendingPathComponent(companion.lastPathComponent))
            }
            guard hasRomfs(staging) || hasCode(staging) || hasSdmc(staging) else {
                throw NSError(domain: "Inkypaint.Mods", code: 1, userInfo: [NSLocalizedDescriptionKey: L("No usable romfs or exefs was copied from %1.", root.path)])
            }
            try fm.moveItem(at: staging, to: to)
        } catch {
            try? fm.removeItem(at: staging)
            throw error
        }
    }
}

/// The Mods page: the game's mods folder, each mod on or off (mods_off= in the game's .ini), and adding one from a
/// folder or an archive. LinkSol's own patches are left to the Online page.
@Observable
@MainActor
final class ModsModel {
    struct Mod: Identifiable, Equatable {
        let name: String
        let on: Bool
        let romfs: Bool
        let code: Bool
        let sdmc: Bool
        let issue: String?
        var id: String { name }
    }

    struct CoxxPatch: Identifiable {
        let id: Int
        let name: String
        let on: Bool
    }

    private(set) var coxxNeedsPreparation = false
    private(set) var coxxPatches: [CoxxPatch] = []
    private(set) var mods: [Mod] = []
    private(set) var needsRecompile = false
    private(set) var busy = false
    var error: String?
    var notice: String?

    private static let section = "Game"
    private static let coxxFolder = "inkypaint-coxxs"

    private func coxxFiles(_ paths: GamePaths) -> (catalog: URL, active: URL) {
        let dir = folder(paths).appendingPathComponent(Self.coxxFolder)
        return (dir.appendingPathComponent("catalog.txt"), folder(paths).deletingLastPathComponent().appendingPathComponent("coxxs-launch.pchtxt"))
    }

    private func coxxLines(_ url: URL) -> [String] {
        guard let file = try? FileHandle(forReadingFrom: url) else { return [] }
        defer { try? file.close() }
        guard let data = try? file.read(upToCount: 256 * 1024 + 1), data.count <= 256 * 1024,
              let text = String(data: data, encoding: .utf8) else { return [] }
        return text.replacingOccurrences(of: "\r\n", with: "\n").components(separatedBy: "\n")
    }

    private func coxxSections(_ lines: [String]) -> [CoxxPatch] {
        var sections: [CoxxPatch] = []
        var comment = ""
        for (index, raw) in lines.enumerated() {
            let line = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            if line == "@stop" { break }
            if line.hasPrefix("//") {
                comment = line.dropFirst(2).trimmingCharacters(in: .whitespaces)
            } else if line == "@enabled" || line == "@disabled" {
                sections.append(CoxxPatch(id: index, name: comment, on: line == "@enabled"))
                comment = ""
            }
        }
        return sections
    }

    private func saveCoxxLines(_ lines: [String], to url: URL) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try lines.joined(separator: "\n").write(to: url, atomically: true, encoding: .utf8)
    }

    func importCoxxPatches(_ url: URL, _ paths: GamePaths, _ settings: GameSettings) {
        guard !paths.isRaiders else { return }
        let files = coxxFiles(paths)
        guard !FileManager.default.fileExists(atPath: files.active.path) else {
            error = L("Turn off the selected patches before replacing the catalog.")
            return
        }
        var lines = coxxLines(url)
        let sections = coxxSections(lines)
        guard lines.first?.trimmingCharacters(in: .whitespacesAndNewlines) ==
            "@nsobid-90550D9101B015325E1A1C2D4195ADB462422D52", !sections.isEmpty else {
            error = L("Choose Coxxs’ Splatoon 3 12.0.1 patch file.")
            return
        }
        for patch in sections { lines[patch.id] = "@disabled" }
        error = nil
        do { try saveCoxxLines(lines, to: files.catalog) }
        catch { self.error = L("Couldn’t save the patch catalog.") }
        refresh(paths, settings)
    }

    func setCoxxPatch(_ id: Int, _ on: Bool, _ paths: GamePaths, _ settings: GameSettings) {
        guard !paths.isRaiders else { return }
        let files = coxxFiles(paths)
        let exists = FileManager.default.fileExists(atPath: files.active.path)
        var lines = coxxLines(exists ? files.active : files.catalog)
        guard coxxSections(lines).contains(where: { $0.id == id }) else { return }
        lines[id] = on ? "@enabled" : "@disabled"
        error = nil
        do {
            if coxxSections(lines).contains(where: { $0.on }) {
                try saveCoxxLines(lines, to: files.active)
            } else if exists {
                try FileManager.default.removeItem(at: files.active)
            }
        } catch { self.error = L("Couldn’t save the patch selection.") }
        refresh(paths, settings)
    }

    func folder(_ paths: GamePaths) -> URL { LinkSolPatches.modsFolder(paths) }

    func refresh(_ paths: GamePaths, _ settings: GameSettings) {
        let off = settings.file.value("mods_off") ?? "", dir = folder(paths)
        let files = coxxFiles(paths)
        let fm = FileManager.default
        let legacy = folder(paths).appendingPathComponent(Self.coxxFolder).appendingPathComponent("exefs/coxxs.pchtxt")
        if !paths.isRaiders && fm.fileExists(atPath: legacy.path) && !fm.fileExists(atPath: files.active.path) {
            do { try fm.moveItem(at: legacy, to: files.active) }
            catch { self.error = L("Couldn’t move the existing Coxxs patch selection.") }
        }
        let active = fm.fileExists(atPath: files.active.path)
        let stamp = try? String(contentsOf: paths.gameDir.appendingPathComponent("\(paths.titleID).abi"), encoding: .utf8)
        coxxNeedsPreparation = !paths.isRaiders && paths.isPrepared && fm.fileExists(atPath: files.catalog.path)
            && !(stamp?.contains("\ncoxxs-launch 1\n") ?? false)
        coxxPatches = paths.isRaiders ? [] : coxxSections(coxxLines(active ? files.active : files.catalog))
        mods = ModFiles.list(dir).filter { !$0.hasPrefix("linksolplus-") && $0 != Self.coxxFolder }.map { name in
            let mod = dir.appendingPathComponent(name)
            let issue = ModFiles.normalizeInstalled(mod)
            return Mod(name: name, on: !ModFiles.isOff(off, name), romfs: ModFiles.hasRomfs(mod), code: ModFiles.hasCode(mod), sdmc: ModFiles.hasSdmc(mod), issue: issue)
        }
        // the code the game was recompiled with, against the code mods played now (LinkSol's included)
        needsRecompile = paths.isPrepared
            && ModFiles.stamp(dir, off: off) != ModFiles.recorded(paths.gameDir.appendingPathComponent("\(paths.titleID).abi"))
    }

    func setOn(_ name: String, _ on: Bool, _ paths: GamePaths, _ settings: GameSettings) {
        settings.setRaw("mods_off", ModFiles.setOff(settings.file.value("mods_off") ?? "", name, !on), section: Self.section)
        refresh(paths, settings)
    }

    func remove(_ name: String, _ paths: GamePaths, _ settings: GameSettings) {
        guard !name.isEmpty, !name.contains("/"), !name.hasPrefix(".") else { return }
        do {
            try FileManager.default.removeItem(at: folder(paths).appendingPathComponent(name))
            notice = L("Removed %1.", name)
        } catch {
            self.error = L("Couldn't remove all of %1. Is the game running?", name)
        }
        settings.setRaw("mods_off", ModFiles.setOff(settings.file.value("mods_off") ?? "", name, false), section: Self.section)
        refresh(paths, settings)
    }

    /// A folder or an archive (.zip, .7z, .rar: the system's bsdtar reads them)
    func add(_ source: URL, _ paths: GamePaths, _ settings: GameSettings) async {
        guard !busy else { return }
        busy = true
        error = nil
        notice = nil
        let mods = folder(paths)
        let result = await Task.detached { () -> (added: [String], error: String?) in
            let fm = FileManager.default
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: source.path, isDirectory: &isDir) else { return ([], L("%1 isn't there any more.", source.lastPathComponent)) }
            try? fm.createDirectory(at: mods, withIntermediateDirectories: true)
            var base = source, unpacked: URL?
            let fallback = isDir.boolValue ? source.lastPathComponent : source.deletingPathExtension().lastPathComponent
            defer { if let unpacked { try? fm.removeItem(at: unpacked) } }
            if !isDir.boolValue {
                let dir = mods.deletingLastPathComponent().appendingPathComponent(".mod-unpacking-\(UUID().uuidString)")
                unpacked = dir
                try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
                let tar = Process()
                tar.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
                tar.arguments = ["-xf", source.path, "-C", dir.path]
                do {
                    try tar.run()
                    tar.waitUntilExit()
                } catch {}
                guard tar.terminationReason == .exit, tar.terminationStatus == 0 else {
                    return ([], L("Couldn't unpack %1. Unpack it yourself and add the folder.", source.lastPathComponent))
                }
                base = dir
            }
            let roots = ModFiles.roots(base)
            if roots.isEmpty {
                return ([], L("%1 has no romfs or exefs folder, so it isn't a mod inkypaint can use. A mod keeps its files in romfs/ (and code patches in exefs/).", fallback))
            }
            var added: [String] = []
            for root in roots {
                let name = ModFiles.freeName(mods, wanted: root == base ? fallback : root.lastPathComponent, fallback: fallback)
                do {
                    try ModFiles.install(root, to: mods.appendingPathComponent(name), packageBase: base)
                } catch {
                    return (added, L("Couldn't copy the mod: %1", error.localizedDescription))
                }
                added.append(name)
            }
            return (added, nil)
        }.value
        busy = false
        error = result.error
        notice = result.added.isEmpty ? nil
            : result.added.count == 1 ? L("Added %1.", result.added[0])
            : L("Added %1 mods: %2.", result.added.count, result.added.joined(separator: ", "))
        refresh(paths, settings)
    }
}
