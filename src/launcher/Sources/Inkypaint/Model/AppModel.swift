// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import AppKit
import Foundation
import Observation

enum Pane: String, Hashable, CaseIterable, Identifiable {
    case play, online, settings, mods, files, keyboardInput, controllerInput
    var id: String { rawValue }
    var title: String {
        switch self {
        case .play: L("Play")
        case .online: L("Online")
        case .keyboardInput: L("Keyboard input")
        case .controllerInput: L("Controller input")
        case .settings: L("Settings")
        case .mods: L("Mods")
        case .files: L("Game Files")
        }
    }
    var symbol: String {
        switch self {
        case .play: "gamecontroller.fill"
        case .online: "person.2.fill"
        case .keyboardInput: "keyboard"
        case .controllerInput: "gamecontroller"
        case .settings: "slider.horizontal.3"
        case .mods: "puzzlepiece.extension.fill"
        case .files: "externaldrive.fill"
        }
    }
}

/// The launcher's state: where the game is, whether it is ready, and the game while it runs.
@Observable
@MainActor
final class AppModel {
    var pane: Pane = .play
    private(set) var paths: GamePaths
    private(set) var settings: GameSettings
    let preparer = Preparer()
    let online = OnlineModel()
    let mods = ModsModel()
    var sources = GameSources()

    private(set) var running: Process?
    private(set) var playStarted: Date?
    private(set) var lastExit: String?
    private(set) var hideWhilePlaying: Bool
    /// LLVM's optimization of the game's code when it is recompiled, which the recompile passes as -O: 0 is the
    /// fastest recompile and the slowest game, 3 the opposite. It applies at the next recompile.
    private(set) var recompileOptimization: Int
    func setRecompileOptimization(_ level: Int) {
        let level = min(3, max(0, level))
        guard level != recompileOptimization else { return }
        recompileOptimization = level
        UserDefaults.standard.set(level, forKey: "recompileOptimization")
    }
    /// With -O2 and a layout profile, the functions the profile ranks first compile at O2 and the rest at O1. It
    /// applies at the next recompile.
    private(set) var recompileProfileTiers: Bool
    func setRecompileProfileTiers(_ on: Bool) {
        guard on != recompileProfileTiers else { return }
        recompileProfileTiers = on
        UserDefaults.standard.set(on, forKey: "recompileProfileTiers")
        // the tiers take the O2 level, so the slider shows it without a choice while they are on
        if on { setRecompileOptimization(2) }
    }
    /// Uses the measured branch profile that matches the game's build when it recompiles. Off compiles without the
    /// weights.
    private(set) var recompileBranchProfiles: Bool
    func setRecompileBranchProfiles(_ on: Bool) {
        guard on != recompileBranchProfiles else { return }
        recompileBranchProfiles = on
        UserDefaults.standard.set(on, forKey: "recompileBranchProfiles")
    }
    let directLaunch: Bool
    var onDirectExit: ((Int32) -> Void)?

    func setHideWhilePlaying(_ on: Bool) {
        hideWhilePlaying = on
        UserDefaults.standard.set(on, forKey: "hideWhilePlaying")
    }

    /// The launcher's own language (Localizer): its catalog code, which a picker sets apart from the game's only when
    /// customLanguages is on. Off, the launcher follows the game ini's language. Both apply at once
    private(set) var customLanguages: Bool
    private(set) var launcherLanguage: String
    var launcherLanguageCode: String { customLanguages ? launcherLanguage : gameLanguageCode }
    /// The catalog of the game ini's language value (SettingsCatalog.languageCatalogs)
    var gameLanguageCode: String {
        let value = Int(settings.file.value("language") ?? "1") ?? 1
        return SettingsCatalog.languageCatalogs.indices.contains(value) ? SettingsCatalog.languageCatalogs[value] : "en"
    }
    func setCustomLanguages(_ on: Bool) {
        guard on != customLanguages else { return }
        // on: the launcher keeps the language it shows now, so nothing changes on screen
        if on { setLauncherLanguage(launcherLanguageCode) }
        customLanguages = on
        UserDefaults.standard.set(on, forKey: "custom_languages")
    }
    func setLauncherLanguage(_ code: String) {
        guard SettingsCatalog.launcherLanguages.contains(where: { $0.code == code }), code != launcherLanguage else { return }
        launcherLanguage = code
        UserDefaults.standard.set(code, forKey: "launcher_language")
    }

    var lastPlayed: Date? {
        get { UserDefaults.standard.object(forKey: "lastPlayed") as? Date }
        set { UserDefaults.standard.set(newValue, forKey: "lastPlayed") }
    }

    init(directTitle: String? = nil, directData: URL? = nil) {
        directLaunch = directTitle != nil
        let saved = UserDefaults.standard.string(forKey: "dataFolder").map { URL(fileURLWithPath: $0) }
        let selected = directTitle ?? UserDefaults.standard.string(forKey: "selectedGame")
        let title = selected == "0400380020056000" ? "0400380020056000" : Game.titleID
        let folder = UserDefaults.standard.string(forKey: "sourceFolder/\(title)").map { URL(fileURLWithPath: $0) }
        let home = FileManager.default.homeDirectoryForCurrentUser
        let data = GamePaths.resolveData(saved: saved, titleID: title, candidates: [
            GamePaths.defaultData,
            home.appendingPathComponent("projects/inkypaint/local/data"),
            home.appendingPathComponent(".local/share/scarletnx"),
        ])
        let package = UserDefaults.standard.string(forKey: "sourcePackage/\(title)").map { URL(fileURLWithPath: $0) }
        let p = GamePaths(data: directData ?? data, titleID: title, sourceFolder: folder, sourcePackage: package)
        paths = p
        settings = GameSettings(url: p.settings, isRaiders: p.isRaiders)
        hideWhilePlaying = UserDefaults.standard.object(forKey: "hideWhilePlaying") as? Bool ?? true
        recompileOptimization = min(3, max(0, UserDefaults.standard.object(forKey: "recompileOptimization") as? Int ?? 3))
        recompileProfileTiers = UserDefaults.standard.object(forKey: "recompileProfileTiers") as? Bool ?? false
        recompileBranchProfiles = UserDefaults.standard.object(forKey: "recompileBranchProfiles") as? Bool ?? true
        customLanguages = UserDefaults.standard.bool(forKey: "custom_languages")
        let code = UserDefaults.standard.string(forKey: "launcher_language") ?? "en"
        launcherLanguage = SettingsCatalog.launcherLanguages.contains(where: { $0.code == code }) ? code : "en"
        // the tiers take the O2 level: a level kept from before they were turned on would apply them to nothing
        if recompileProfileTiers && recompileOptimization != 2 { recompileOptimization = 2 }
        online.settings = settings
        if !p.isPrepared { pane = .files }
        Localizer.shared.use(launcherLanguageCode)
    }

    var isPrepared: Bool { paths.isPrepared }

    /// Every game the launcher runs, with whether it is set up in the data folder. The game chooser lists them all
    struct GameEntry: Identifiable {
        let titleID: String
        let name: String
        let version: String
        let installed: Bool
        let selected: Bool
        var id: String { titleID }
    }
    var games: [GameEntry] {
        [Game.titleID, "0400380020056000"].map { title in
            var p = paths
            p.titleID = title
            return GameEntry(titleID: title, name: p.name, version: p.version, installed: p.isPrepared,
                             selected: title == paths.titleID)
        }
    }
    var installedCount: Int { games.filter(\.installed).count }
    /// The game chooser: shown at the start when two games are set up, and from the sidebar's game card
    var showsGameChooser = false
    var isPlaying: Bool { running != nil }

    /// Uses another data folder: one `inkypaint.sh prepare` filled (the repository's local/data), or a new place for
    /// this app's own preparation.
    func useDataFolder(_ url: URL) {
        guard !isPlaying, !preparer.isRunning else { return }
        let url = GamePaths.dataRoot(url)
        paths.data = url
        settings = GameSettings(url: paths.settings, isRaiders: paths.isRaiders)
        online.settings = settings
        if url == GamePaths.defaultData {
            UserDefaults.standard.removeObject(forKey: "dataFolder")
        } else {
            UserDefaults.standard.set(url.path, forKey: "dataFolder")
        }
    }

    func selectGame(_ title: String) {
        guard [Game.titleID, "0400380020056000"].contains(title),
              title != paths.titleID, !isPlaying, !preparer.isRunning else { return }
        let folder = UserDefaults.standard.string(forKey: "sourceFolder/\(title)").map { URL(fileURLWithPath: $0) }
        let package = UserDefaults.standard.string(forKey: "sourcePackage/\(title)").map { URL(fileURLWithPath: $0) }
        paths = GamePaths(data: paths.data, titleID: title, sourceFolder: folder, sourcePackage: package)
        UserDefaults.standard.set(title, forKey: "selectedGame")
        settings = GameSettings(url: paths.settings, isRaiders: paths.isRaiders)
        online.settings = settings
        preparer.reset()
        setupStep = .idle
        setupOnline = false
        lastExit = nil
        refreshMods()
        pane = paths.isPrepared ? .play : .files
    }

    @discardableResult
    func useDecryptedFolder(_ url: URL) -> Bool {
        guard paths.isRaiders, !isPlaying, !preparer.isRunning else { return false }
        let fm = FileManager.default
        var isDirectory: ObjCBool = false
        guard (try? url.appendingPathComponent("exefs/main").resourceValues(forKeys: [.isRegularFileKey]))?.isRegularFile == true,
              fm.fileExists(atPath: url.appendingPathComponent("romfs").path, isDirectory: &isDirectory),
              isDirectory.boolValue else { return false }
        paths.sourceFolder = url
        paths.sourcePackage = nil
        UserDefaults.standard.removeObject(forKey: "sourcePackage/\(paths.titleID)")
        UserDefaults.standard.set(url.path, forKey: "sourceFolder/\(paths.titleID)")
        return true
    }

    @discardableResult
    func useNupFile(_ url: URL) -> Bool {
        guard paths.isRaiders, !isPlaying, !preparer.isRunning, url.pathExtension.lowercased() == "nup",
              let handle = try? FileHandle(forReadingFrom: url) else { return false }
        defer { try? handle.close() }
        guard (try? handle.read(upToCount: 4)) == Data([0x4e, 0x55, 0x50, 1]) else { return false }
        paths.sourceFolder = nil
        paths.sourcePackage = url.standardizedFileURL
        UserDefaults.standard.removeObject(forKey: "sourceFolder/\(paths.titleID)")
        UserDefaults.standard.set(paths.sourcePackage!.path, forKey: "sourcePackage/\(paths.titleID)")
        preparer.reset()
        return true
    }

    func refreshMods() { mods.refresh(paths, settings) }

    func refresh() {
        settings.reload()
        // a preparation that just finished: the game and its settings are there now
        if case .done = preparer.phase {
            settings = GameSettings(url: paths.settings, isRaiders: paths.isRaiders)
            online.settings = settings
        }
        refreshMods()
    }

    /// The preparation's phase changed: one that just finished compiled in the patches there were
    func preparationChanged() {
        refresh()
        guard case .done = preparer.phase else { return }
        if LinkSolPatches.compiledIn(paths) { online.patches.recompiled() }
        // online play on in the game's settings, which the preparation has just made
        if setupOnline, online.isSignedIn { online.setPlaysOnline(true) }
        setupOnline = false
    }

    /// Recompiles the game, for the LinkSol patches: the extraction is kept, so it is the recompile alone
    func recompile() {
        pane = .files
        preparer.reset()
        preparer.start(sources: sources, paths: paths, recompileOnly: true, optimization: recompileOptimization,
                       profileTiers: recompileProfileTiers, branchProfiles: recompileBranchProfiles)
    }

    func prepare() {
        preparer.start(sources: sources, paths: paths, optimization: recompileOptimization,
                       profileTiers: recompileProfileTiers, branchProfiles: recompileBranchProfiles)
    }

    // MARK: online play before the preparation

    /// LinkSol's patches are compiled into the game, so they come before its preparation: a game prepared first and
    /// signed in to afterwards had to be recompiled again for them
    enum SetupStep: Equatable {
        case idle
        case askingOnline       // no account: sign in, or prepare without online play
        case downloadingPatches // signed in: the patches first, then the preparation
    }
    private(set) var setupStep: SetupStep = .idle
    private var setupOnline = false // the preparation under way is for online play

    /// The Prepare button: signed in, the patches and then the preparation; otherwise the question first
    func requestPrepare() {
        guard setupStep == .idle, !preparer.isRunning else { return }
        if paths.isRaiders {
            prepare()
        } else if online.isSignedIn {
            Task { await prepareWithPatches() }
        } else {
            setupStep = .askingOnline
        }
    }
    /// The question's answers
    func prepareOffline() {
        guard setupStep == .askingOnline else { return }
        setupStep = .idle
        setupOnline = false
        prepare()
    }
    func cancelSetup() {
        if setupStep == .askingOnline { setupStep = .idle }
    }
    /// The newest patches into the game's mods folder, then the preparation, which compiles them in. A download that
    /// fails leaves them to the Online page: the game is prepared all the same, and plays offline until then
    func prepareWithPatches() async {
        guard setupStep != .downloadingPatches, !preparer.isRunning, online.isSignedIn else { return }
        setupStep = .downloadingPatches
        setupOnline = true
        await online.patches.update(paths)
        setupStep = .idle
        prepare()
    }

    // MARK: playing

    private var launchLog: URL?
    private var stopRequested = false

    private func launchRecord(_ log: URL, _ message: String) {
        let sidecar = log.appendingPathExtension("exit.log")
        if !FileManager.default.fileExists(atPath: sidecar.path) {
            FileManager.default.createFile(atPath: sidecar.path, contents: nil)
        }
        guard let out = try? FileHandle(forWritingTo: sidecar) else { return }
        defer { try? out.close() }
        let timestamp = ISO8601DateFormatter().string(from: Date())
        _ = try? out.seekToEnd()
        try? out.write(contentsOf: Data("\(timestamp) \(message)\n".utf8))
    }

    func uploadSupportLogs() async -> String {
        guard !isPlaying, online.isSignedIn else { return L("Close the game and sign in to LinkSol first.") }
        let fm = FileManager.default
        let keys: Set<URLResourceKey> = [.isRegularFileKey, .isSymbolicLinkKey, .contentModificationDateKey]
        let prefix = "game-\(paths.titleID)-"
        let records = (try? fm.contentsOfDirectory(at: GamePaths.logs, includingPropertiesForKeys: Array(keys))) ?? []
        func modified(_ url: URL) -> Date {
            (try? url.resourceValues(forKeys: keys).contentModificationDate) ?? .distantPast
        }
        func regular(_ url: URL) -> Bool {
            guard let values = try? url.resourceValues(forKeys: keys) else { return false }
            return values.isRegularFile == true && values.isSymbolicLink != true
        }
        let record = records.filter {
            $0.lastPathComponent.hasPrefix(prefix) && $0.lastPathComponent.hasSuffix(".log.exit.log") && regular($0)
        }.max { modified($0) < modified($1) }
        var logs: [String: String] = [:]
        func add(_ kind: String, _ url: URL) {
            guard regular(url), let file = try? FileHandle(forReadingFrom: url) else { return }
            defer { try? file.close() }
            do {
                let limit = 128 * 1024
                let size = try file.seekToEnd()
                try file.seek(toOffset: 0)
                var data = try file.read(upToCount: size > limit ? 16 * 1024 : limit) ?? Data()
                if size > limit {
                    data.append(Data("\n[Middle of log omitted]\n".utf8))
                    let tail = limit - data.count
                    try file.seek(toOffset: size - UInt64(tail))
                    data.append(try file.read(upToCount: tail) ?? Data())
                }
                if !data.isEmpty { logs[kind] = data.base64EncodedString() }
            } catch { return }
        }
        if let record {
            let launcher = record.deletingPathExtension().deletingPathExtension()
            add("launcher", launcher)
            add("exit", record)
            if let encoded = logs["exit"], let data = Data(base64Encoded: encoded),
               let timestamp = String(decoding: data, as: UTF8.self).split(separator: " ").first,
               let start = ISO8601DateFormatter().date(from: String(timestamp)) {
                let end = modified(record)
                for (kind, url) in [("runtime", paths.gameLog),
                                    ("threads", paths.gameLog.deletingLastPathComponent().appendingPathComponent("threads.txt"))] {
                    let date = modified(url)
                    if date >= start.addingTimeInterval(-1) && date <= end.addingTimeInterval(1) { add(kind, url) }
                }
            }
        } else {
            add("runtime", paths.gameLog)
        }
        return await online.uploadSupportLogs(game: paths.titleID, logs: logs)
    }

    func play() {
        guard running == nil, isPrepared, !preparer.isRunning else { return }
        lastExit = nil
        launchLog = nil
        stopRequested = false
        do {
            try FileManager.default.createDirectory(at: GamePaths.logs, withIntermediateDirectories: true)
            let log = GamePaths.logs.appendingPathComponent("game-\(paths.titleID)-\(Self.stamp())-\(UUID().uuidString.prefix(8)).log")
            launchLog = log
            launchRecord(log, "Starting game")
            try deployRuntime()
            FileManager.default.createFile(atPath: log.path, contents: nil)
            let out = try FileHandle(forWritingTo: log)

            // online, the game signs in to LinkSol itself: the password goes on its stdin, never on its command line
            // or in the game's settings; the launcher's owner-only credential store keeps it between launches
            if settings.file.value("linksol") == "1" {
                guard online.isSignedIn else {
                    throw NSError(domain: "Inkypaint", code: 1, userInfo: [NSLocalizedDescriptionKey: L("Sign in to LinkSol in the launcher before playing online.")])
                }
                online.setPlaysOnline(true)
            }
            let password = online.passwordForGame()
            if settings.file.value("linksol") == "1" && password == nil {
                throw NSError(domain: "Inkypaint", code: 1, userInfo: [NSLocalizedDescriptionKey: L("Your LinkSol credential is unavailable. Sign in again in the launcher.")])
            }
            let input = Pipe()
            let p = Process()
            p.executableURL = paths.executable
            p.currentDirectoryURL = paths.gameDir
            var environment = Bundled.environment(extra: password == nil ? [:] : ["INKYPAINT_LINKSOL_STDIN": "1"])
            if password == nil { environment.removeValue(forKey: "INKYPAINT_LINKSOL_STDIN") }
            if directLaunch { environment.removeValue(forKey: "INKYPAINT_LAUNCHER") }
            p.environment = environment
            p.standardInput = input
            p.standardOutput = out
            p.standardError = out
            p.terminationHandler = { [weak self] proc in
                try? out.close()
                let status = proc.terminationStatus, reason = proc.terminationReason
                Task { @MainActor in self?.ended(status: status, reason: reason, log: log) }
            }
            try p.run()
            launchRecord(log, "Started PID \(p.processIdentifier)")
            if let password { input.fileHandleForWriting.write(Data((password + "\n").utf8)) }
            try? input.fileHandleForWriting.close()
            running = p
            playStarted = Date()
            lastPlayed = Date()
            if hideWhilePlaying && !directLaunch {
                DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) { [weak self] in
                    if self?.running != nil { NSApp.hide(nil) }
                }
            }
        } catch {
            if let launchLog { launchRecord(launchLog, "Launch failed: \(error.localizedDescription)") }
            lastExit = L("The game couldn't start: %1", error.localizedDescription)
        }
    }

    func stop() {
        guard let running else { return }
        stopRequested = true
        if let launchLog { launchRecord(launchLog, "Launcher requested termination") }
        running.terminate()
    }

    private func ended(status: Int32, reason: Process.TerminationReason, log: URL) {
        let ran = playStarted.map { Date().timeIntervalSince($0) } ?? 0
        let result = reason == .uncaughtSignal ? "Terminating signal \(status)" : "Process exit status \(status)"
        launchRecord(log, "\(result), elapsed \(Int(ran)) s, launcher stop requested: \(stopRequested)")
        running = nil
        playStarted = nil
        settings.reload()
        if directLaunch {
            onDirectExit?(reason == .uncaughtSignal ? 1 : status)
            return
        }
        NSApp.unhide(nil)
        NSApp.activate()
        // a game that stops by itself within seconds didn't start: say so, with where to look
        if !stopRequested && (reason == .uncaughtSignal || (status != 0 && ran < 20)) {
            lastExit = L("The game stopped unexpectedly (status %1). Its log is in %2.", status, log.abbreviatedPath)
        }
    }

    /// The game runs a copy of the runtime named after it (ScarletNX finds the game's code by that name). A newer app
    /// brings a newer runtime: it is copied over the old one before the game starts.
    private func deployRuntime() throws {
        guard let runtime = Bundled.runtime else { return }
        let fm = FileManager.default
        let a = try? fm.attributesOfItem(atPath: runtime.path), b = try? fm.attributesOfItem(atPath: paths.executable.path)
        let same = (a?[.size] as? Int) == (b?[.size] as? Int)
            && ((a?[.modificationDate] as? Date) ?? .distantPast) <= ((b?[.modificationDate] as? Date) ?? .distantPast)
        guard !same else { return }
        let tmp = paths.executable.appendingPathExtension("new")
        try? fm.removeItem(at: tmp)
        try fm.copyItem(at: runtime, to: tmp)
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: tmp.path)
        _ = try fm.replaceItemAt(paths.executable, withItemAt: tmp)
    }

    private static func stamp() -> String {
        let f = DateFormatter()
        f.dateFormat = "yyyyMMdd-HHmmss"
        return f.string(from: Date())
    }
}
