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

/// Managed nxnative builds and per-game data in the launcher’s installation folder.
struct GamePaths: Equatable {
    var data: URL
    var titleID: String = Game.titleID
    var sourceFolder: URL? = nil
    var sourcePackage: URL? = nil
    var importedApp: URL? = nil

    var isRaiders: Bool { titleID == "0400380020056000" }
    var name: String { isRaiders ? "Splatoon Raiders" : Game.name }
    var version: String { isRaiders ? "Experimental" : Game.version }

    static var appSupport: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Inkypaint-nxnative-launcher", isDirectory: true)
    }
    static var defaultData: URL { appSupport.appendingPathComponent("data", isDirectory: true) }
    static var logs: URL {
        FileManager.default.urls(for: .libraryDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Logs/Inkypaint-nxnative-launcher", isDirectory: true)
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
        let main = try? folder.appendingPathComponent("exefs/main").resolvingSymlinksInPath().resourceValues(forKeys: [.isRegularFileKey])
        let romfs = try? folder.appendingPathComponent("romfs").resolvingSymlinksInPath().resourceValues(forKeys: [.isDirectoryKey])
        return main?.isRegularFile == true && romfs?.isDirectory == true
    }
    var recompiled: URL { data.appendingPathComponent("recompiled", isDirectory: true) }
    var gameDir: URL { recompiled.appendingPathComponent(titleID, isDirectory: true) }
    var managedApp: URL { gameDir.appendingPathComponent("Game.app", isDirectory: true) }
    var buildWork: URL { data.appendingPathComponent("nxnative-build/\(titleID)", isDirectory: true) }
    var runtimeSave: URL { gameDir.appendingPathComponent("save", isDirectory: true) }
    var bcat: URL { gameDir.appendingPathComponent("bcat", isDirectory: true) }
    var gameApp: URL {
        if (try? Self.titleInApp(managedApp)) == titleID { return managedApp }
        if let importedApp { return importedApp }
        if let path = UserDefaults.standard.string(forKey: "nxnativeApp/\(titleID)") {
            return URL(fileURLWithPath: path)
        }
        if titleID == Game.titleID,
           let seed = Bundle.main.object(forInfoDictionaryKey: "InkypaintNxnativeGame") as? String {
            return URL(fileURLWithPath: seed)
        }
        return managedApp
    }
    var executable: URL { gameApp.appendingPathComponent("Contents/MacOS/nxnative") }
    var fixups: URL { gameApp.appendingPathComponent("Contents/Resources/dm/main.fixups.tsv") }
    static func titleInApp(_ app: URL) throws -> String? {
        let contents = app.appendingPathComponent("Contents")
        guard FileManager.default.isExecutableFile(atPath: contents.appendingPathComponent("MacOS/nxnative").path),
              FileManager.default.isExecutableFile(atPath: contents.appendingPathComponent("MacOS/dmhost").path),
              FileManager.default.fileExists(atPath: contents.appendingPathComponent("Resources/dm/main.patched.bin").path),
              FileManager.default.fileExists(atPath: contents.appendingPathComponent("Resources/romfs.img").path) else { return nil }
        let data = try Data(contentsOf: contents.appendingPathComponent("Info.plist"))
        let plist = try PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any]
        return plist?["DMTitleID"] as? String
    }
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
        [runtimeSave]
    }

    /// The extraction is whole: the executable and the RomFS are both there.
    var isExtracted: Bool { Self.holdsGame(work) }
    var isPrepared: Bool { (try? Self.titleInApp(gameApp)) == titleID }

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

enum Bundled {
    static var source: URL? {
        let env = ProcessInfo.processInfo.environment
        let configured = env["INKYPAINT_NXNATIVE_ROOT"] ?? Bundle.main.object(forInfoDictionaryKey: "InkypaintNxnativeRoot") as? String
        guard let configured else { return nil }
        let folder = URL(fileURLWithPath: configured, isDirectory: true)
        return FileManager.default.fileExists(atPath: folder.appendingPathComponent("scripts/build_ipa_from_nsp.py").path) ? folder : nil
    }

    static var python: URL {
        let path = ProcessInfo.processInfo.environment["INKYPAINT_NXNATIVE_PYTHON"]
            ?? Bundle.main.object(forInfoDictionaryKey: "InkypaintNxnativePython") as? String
            ?? "/opt/homebrew/bin/python3"
        return URL(fileURLWithPath: path)
    }

    static func environment(extra: [String: String] = [:]) -> [String: String] {
        var env = ProcessInfo.processInfo.environment
        let toolDirectory = python.deletingLastPathComponent().path
        env["PATH"] = [toolDirectory, "/opt/homebrew/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin", env["PATH"] ?? ""].joined(separator: ":")
        env.removeValue(forKey: "INKYPAINT_GRID0_STDIN")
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
