// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import AppKit
import Foundation
import CryptoKit

/// Supported game identities and the verified Splatoon 3 build.
enum Game {
    static let name = "Splatoon 3"
    static let titleID = "0100C2500FC20000"
    static let updateID = "0100C2500FC20800"
    static let version = "11.3.0"
}

/// Where a game's files live: ScarletNX's data folder (its `--data`), with the extraction in `work/` and the
/// recompiled game, its settings and its log in `recompiled/<title ID>/`.
struct GamePaths: Equatable {
    var data: URL
    var titleID: String = Game.titleID
    var sourceFolder: URL? = nil
    var sourcePackage: URL? = nil

    var isRaiders: Bool { titleID == "0400380020056000" }
    var name: String { isRaiders ? "Splatoon Raiders" : Game.name }
    var version: String { isRaiders ? L("Experimental") : Game.version }

    static var appSupport: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("inkypaint", isDirectory: true)
    }
    static var defaultData: URL { appSupport.appendingPathComponent("data", isDirectory: true) }
    static var logs: URL {
        FileManager.default.urls(for: .libraryDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Logs/inkypaint", isDirectory: true)
    }

    var work: URL {
        if let sourceFolder { return sourceFolder }
        if isRaiders, let package = sourcePackage {
            var identity = Data(package.standardizedFileURL.path.utf8)
            if let handle = try? FileHandle(forReadingFrom: package) {
                if let header = try? handle.read(upToCount: 128) { identity.append(header) }
                try? handle.close()
            }
            let size = (try? package.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0
            identity.append(Data(String(size).utf8))
            let key = SHA256.hash(data: identity).map { String(format: "%02x", $0) }.joined()
            return data.appendingPathComponent("work/raiders-nup/\(key)", isDirectory: true)
        }
        // a game set up without a work/ folder keeps its extraction in its own data folder: it is recompiled from there
        let own = data.appendingPathComponent(isRaiders ? "work/raiders" : "work/splatoon3", isDirectory: true)
        let kept = gameDir.appendingPathComponent("\(titleID)_data", isDirectory: true)
        return !Self.holdsGame(own) && Self.holdsGame(kept) ? kept : own
    }
    /// An extraction is whole: the executable and the RomFS are both there.
    static func holdsGame(_ folder: URL) -> Bool {
        let main = try? folder.appendingPathComponent("exefs/main").resourceValues(forKeys: [.isRegularFileKey])
        let romfs = try? folder.appendingPathComponent("romfs").resourceValues(forKeys: [.isDirectoryKey])
        return main?.isRegularFile == true && romfs?.isDirectory == true
    }
    var recompiled: URL { data.appendingPathComponent("recompiled", isDirectory: true) }
    var gameDir: URL { recompiled.appendingPathComponent(titleID, isDirectory: true) }
    var executable: URL { gameDir.appendingPathComponent(titleID) }
    var settings: URL { gameDir.appendingPathComponent("\(titleID).ini") }
    var gameLog: URL { gameDir.appendingPathComponent("\(titleID).log") }

    static var runtimeUserData: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("scarletnx", isDirectory: true)
    }

    /// Match snx_menu_dir: only the runtime's user folder or a .scarletnx ancestor is a shared data root.
    /// The launcher's inkypaint/data installation folder is not a runtime shared data root.
    func sharedSaveDirectory(userData: URL = GamePaths.runtimeUserData) -> URL {
        let userData = userData.resolvingSymlinksInPath().standardizedFileURL
        var folder = gameDir.resolvingSymlinksInPath().standardizedFileURL
        while folder.path != "/" {
            if folder == userData || folder.lastPathComponent == ".scarletnx" {
                return folder.appendingPathComponent("save", isDirectory: true)
            }
            folder.deleteLastPathComponent()
        }
        return userData.appendingPathComponent("save", isDirectory: true)
    }

    /// Existing saves can still use the other layout: the runtime plays them where they are until migrated.
    /// Return both roots when both hold saves, so the launcher does not hide either copy.
    func saveDirectories(layout: String = "global", userData: URL = GamePaths.runtimeUserData) -> [URL] {
        let fm = FileManager.default
        let global = sharedSaveDirectory(userData: userData)
        let game = gameDir.appendingPathComponent("\(titleID)_data/save", isDirectory: true)
        func hasContents(_ folder: URL) -> Bool {
            !((try? fm.contentsOfDirectory(atPath: folder.path)) ?? []).isEmpty
        }
        let kinds = (try? fm.contentsOfDirectory(atPath: global.path)) ?? []
        let hasGlobal = kinds.contains { kind in
            (kind.hasPrefix("user.") || ["device", "bcat", "cache"].contains(kind))
                && hasContents(global.appendingPathComponent(kind).appendingPathComponent(titleID))
        }
        let ordered = layout == "game" ? [game, global] : [global, game]
        let existing = ordered.filter { $0 == global ? hasGlobal : hasContents(game) }
        return existing.isEmpty ? [ordered[0]] : existing
    }

    /// The extraction is whole: the executable and the RomFS are both there.
    var isExtracted: Bool { Self.holdsGame(work) }
    /// A runtime alone cannot start a game: its compiled module and main program must also exist.
    var isPrepared: Bool {
        let fm = FileManager.default
        return fm.isExecutableFile(atPath: executable.path)
            && fm.fileExists(atPath: gameDir.appendingPathComponent("\(titleID)_code.so").path)
            && fm.fileExists(atPath: gameDir.appendingPathComponent("\(titleID)_data/exefs/main").path)
    }

    /// Accept the data root, recompiled/, or an individual game's folder from Finder.
    static func dataRoot(_ url: URL) -> URL {
        let url = URL(fileURLWithPath: url.standardizedFileURL.path, isDirectory: true)
        if [Game.titleID, "0400380020056000"].contains(url.lastPathComponent),
           url.deletingLastPathComponent().lastPathComponent == "recompiled" {
            return url.deletingLastPathComponent().deletingLastPathComponent()
        }
        return url.lastPathComponent == "recompiled" ? url.deletingLastPathComponent() : url
    }

    /// Keep an existing explicit location. Recover a stale preference only from a complete installation.
    static func resolveData(saved: URL?, titleID: String, candidates: [URL]) -> URL {
        if let saved, FileManager.default.fileExists(atPath: dataRoot(saved).path) { return dataRoot(saved) }
        let roots = candidates.map(dataRoot)
        if let found = roots.first(where: { GamePaths(data: $0, titleID: titleID).isPrepared }) { return found }
        if let found = roots.first(where: looksPrepared) { return found }
        return defaultData
    }

    /// A data folder from `inkypaint.sh prepare` (the repository's `local/data`) or this app's own.
    static func looksPrepared(_ data: URL) -> Bool {
        [Game.titleID, "0400380020056000"].contains { GamePaths(data: dataRoot(data), titleID: $0).isPrepared }
    }
}

/// What the app carries inside itself (scripts/package-launcher.sh puts it there). Running from Xcode or `swift run`,
/// the environment points at a build instead: INKYPAINT_RUNTIME (build/macos/scarletnx) and INKYPAINT_MOLTENVK.
enum Bundled {
    static var runtime: URL? {
        if let path = ProcessInfo.processInfo.environment["INKYPAINT_RUNTIME"] { return URL(fileURLWithPath: path) }
        return Bundle.main.url(forAuxiliaryExecutable: "scarletnx")
    }
    static var frameworks: URL? { Bundle.main.privateFrameworksURL }
    static var moltenVK: URL? {
        if let path = ProcessInfo.processInfo.environment["INKYPAINT_MOLTENVK"] { return URL(fileURLWithPath: path) }
        guard let url = frameworks?.appendingPathComponent("libMoltenVK.dylib"),
              FileManager.default.fileExists(atPath: url.path) else { return nil }
        return url
    }
    static var isComplete: Bool { runtime.map { FileManager.default.isExecutableFile(atPath: $0.path) } == true && moltenVK != nil }

    /// The environment the runtime runs in. The game's copy of the runtime lives in the data folder, away from the
    /// app's Frameworks, so the dynamic loader is told where LLVM is; SDL is told where Vulkan (MoltenVK) is.
    static func environment(extra: [String: String] = [:]) -> [String: String] {
        var env = ProcessInfo.processInfo.environment
        if let frameworks, FileManager.default.fileExists(atPath: frameworks.path) {
            env["DYLD_LIBRARY_PATH"] = frameworks.path
        }
        if let moltenVK { env["SDL_VULKAN_LIBRARY"] = moltenVK.path }
        env["MVK_CONFIG_LOG_LEVEL"] = env["MVK_CONFIG_LOG_LEVEL"] ?? "2"
        extra.forEach { env[$0.key] = $0.value }
        return env
    }
}

extension URL {
    /// Bytes free for large files on this URL's volume.
    var freeSpace: Int64? {
        let values = try? resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey])
        return values?.volumeAvailableCapacityForImportantUsage
    }
    var abbreviatedPath: String { (path as NSString).abbreviatingWithTildeInPath }
    func revealInFinder() { NSWorkspace.shared.activateFileViewerSelecting([self]) }
}
