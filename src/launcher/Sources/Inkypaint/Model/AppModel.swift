// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import AppKit
import Foundation
import Observation

enum Pane: String, Hashable, CaseIterable, Identifiable {
    static let allCases: [Pane] = [.play, .online, .settings, .files]
    case play, online, settings, mods, files, keyboardInput, controllerInput
    var id: String { rawValue }
    var title: String {
        switch self {
        case .play: "Play"
        case .online: "Online"
        case .keyboardInput: "Keyboard input"
        case .controllerInput: "Controller input"
        case .settings: "Settings"
        case .mods: "Mods"
        case .files: "Game Files"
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
    let directLaunch: Bool
    var onDirectExit: ((Int32) -> Void)?

    func setHideWhilePlaying(_ on: Bool) {
        hideWhilePlaying = on
        UserDefaults.standard.set(on, forKey: "hideWhilePlaying")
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
        online.settings = settings
        if !p.isPrepared { pane = .files }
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
    private(set) var launching = false
    private var launchTask: Task<Void, Never>?
    var isPlaying: Bool { launching || running != nil }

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
    func useDecryptedFolder(_ url: URL, remember: Bool = true) -> Bool {
        guard !isPlaying, !preparer.isRunning else { return false }
        let fm = FileManager.default
        var isDirectory: ObjCBool = false
        guard (try? url.appendingPathComponent("exefs/main").resourceValues(forKeys: [.isRegularFileKey]))?.isRegularFile == true,
              fm.fileExists(atPath: url.appendingPathComponent("romfs").path, isDirectory: &isDirectory),
              isDirectory.boolValue else { return false }
        paths.sourceFolder = url
        paths.sourcePackage = nil
        if remember {
            UserDefaults.standard.removeObject(forKey: "sourcePackage/\(paths.titleID)")
            UserDefaults.standard.set(url.path, forKey: "sourceFolder/\(paths.titleID)")
        }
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

    func useGameApp(_ url: URL) -> Bool {
        guard !isPlaying, !preparer.isRunning,
              (try? GamePaths.titleInApp(url)) == paths.titleID else { return false }
        UserDefaults.standard.set(url.path, forKey: "nxnativeApp/\(paths.titleID)")
        paths = GamePaths(data: paths.data, titleID: paths.titleID, sourceFolder: paths.sourceFolder,
                          sourcePackage: paths.sourcePackage, importedApp: url)
        pane = .play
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
        if Grid0Patches.compiledIn(paths) { online.patches.recompiled() }
        // online play on in the game's settings, which the preparation has just made
        if setupOnline, online.isSignedIn { online.setPlaysOnline(Grid0Patches.compiledIn(paths)) }
        setupOnline = false
    }

    /// Recompiles the game, for the LinkSol patches: the extraction is kept, so it is the recompile alone
    func recompile() {
        pane = .files
        preparer.reset()
        prepare()
    }

    func prepare() { preparer.start(sources: sources, paths: paths) }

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

    private var onlineRefresh: Task<Void, Never>?
    private var onlineImages: Task<Void, Never>?
    private var onlinePresenceTitle: String?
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
        guard !isPlaying, online.isSignedIn else { return "Close the game and sign in to LinkSol first." }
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
        guard !isPlaying, isPrepared, !preparer.isRunning else { return }
        launching = true
        launchTask = Task { await launchGame() }
    }

    private func launchGame() async {
        defer { launching = false; launchTask = nil }
        lastExit = nil
        launchLog = nil
        stopRequested = false
        do {
            try FileManager.default.createDirectory(at: GamePaths.logs, withIntermediateDirectories: true)
            let log = GamePaths.logs.appendingPathComponent("game-\(paths.titleID)-\(Self.stamp())-\(UUID().uuidString.prefix(8)).log")
            launchLog = log
            launchRecord(log, "Starting game")
            FileManager.default.createFile(atPath: log.path, contents: nil)
            let out = try FileHandle(forWritingTo: log)

            let onlineRequested = settings.file.value("grid0") == "1"
            if onlineRequested && !Grid0Patches.compiledIn(paths) {
                throw Grid0Error.refused("Prepare the game with the Grid0+ patches before playing with online services enabled.")
            }
            let credential = try await online.gameCredential()
            let accountCache = online.friendCache(paths)
            let friends = accountCache.appendingPathComponent("friends.bin")
            if credential != nil {
                do {
                    try await online.publishFriendSnapshot(to: friends)
                } catch { launchRecord(log, "Grid0+ friends could not be refreshed.") }
                do { try await online.syncDelivery(paths) }
                catch { launchRecord(log, "Grid0+ delivery refresh failed; using the local cache.") }
            }
            try Task.checkCancellation()
            let input = Pipe()
            let p = Process()
            p.executableURL = paths.executable
            p.arguments = ["--no-launcher"]
            try FileManager.default.createDirectory(at: paths.gameDir, withIntermediateDirectories: true)
            p.currentDirectoryURL = paths.gameDir
            var environment = Bundled.environment(extra: credential == nil ? [:] : ["INKYPAINT_GRID0_STDIN": "1"])
            environment["DM_GRID0_SERVER"] = credential == nil ? nil : online.server
            environment["DM_GRID0_IMAGES"] = credential == nil ? nil : accountCache.appendingPathComponent("images").path
            environment["DM_GRID0_FRIENDS"] = credential == nil ? nil : friends.path
            environment["DM_GRID0_BCAT"] = paths.bcat.path
            environment["DM_GRID0_BCAT_SYNC"] = credential == nil ? nil : "1"
            environment["DM_SAVE"] = paths.runtimeSave.path
            environment["DM_ROOT"] = paths.gameDir.path
            environment["DM_TEMP"] = paths.gameDir.appendingPathComponent("temp").path
            try FileManager.default.createDirectory(at: paths.runtimeSave, withIntermediateDirectories: true)
            try FileManager.default.createDirectory(at: paths.gameDir.appendingPathComponent("temp"), withIntermediateDirectories: true)
            p.standardInput = input
            for (key, variable) in [("fullscreen", "DM_FULLSCREEN"), ("docked", "DM_OPMODE"),
                                    ("offline_player_name", "DM_NICK")] {
                if let value = settings.file.value(key), !value.isEmpty { environment[variable] = value }
            }
            let languages = ["ja", "en-US", "fr", "de", "it", "es", "zh-Hans", "ko", "nl", "pt",
                             "ru", "zh-Hant", "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"]
            if let n = settings.file.value("language").flatMap(Int.init), languages.indices.contains(n) {
                environment["DM_LANG"] = languages[n]
            }
            environment["DM_LOG_PATH"] = log.path
            p.environment = environment
            p.standardOutput = out
            p.standardError = out
            p.terminationHandler = { [weak self] proc in
                try? out.close()
                let status = proc.terminationStatus, reason = proc.terminationReason
                Task { @MainActor in self?.ended(status: status, reason: reason, log: log) }
            }
            try p.run()
            launchRecord(log, "Started PID \(p.processIdentifier)")
            if let credential { try? input.fileHandleForWriting.write(contentsOf: credential) }
            try? input.fileHandleForWriting.close()
            running = p
            if credential != nil {
                let gamePaths = paths
                onlinePresenceTitle = gamePaths.titleID
                onlineImages = Task { await online.syncFriendImages(gamePaths) }
                onlineRefresh = Task { [weak self] in
                    var beats = 0
                    while !Task.isCancelled {
                        guard let self, self.running === p, self.online.playsOnline else { return }
                        if beats.isMultiple(of: 2) { await self.online.gamePresence(gamePaths.titleID, playing: true) }
                        do { try await Task.sleep(for: .seconds(30)) } catch { return }
                        guard self.running === p else { return }
                        try? await self.online.publishFriendSnapshot(to: friends)
                        beats += 1
                    }
                }
            }
            playStarted = Date()
            lastPlayed = Date()
            if hideWhilePlaying && !directLaunch {
                DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) { [weak self] in
                    if self?.running != nil { NSApp.hide(nil) }
                }
            }
        } catch is CancellationError {
            return
        } catch {
            if let launchLog { launchRecord(launchLog, "Launch failed: \(error.localizedDescription)") }
            lastExit = "The game couldn't start: \(error.localizedDescription)"
            if directLaunch { onDirectExit?(1) }
        }
    }

    func stop() {
        guard let running else { launchTask?.cancel(); return }
        stopRequested = true
        if let launchLog { launchRecord(launchLog, "Launcher requested termination") }
        running.terminate()
    }

    private func ended(status: Int32, reason: Process.TerminationReason, log: URL) {
        let ran = playStarted.map { Date().timeIntervalSince($0) } ?? 0
        let result = reason == .uncaughtSignal ? "Terminating signal \(status)" : "Process exit status \(status)"
        launchRecord(log, "\(result), elapsed \(Int(ran)) s, launcher stop requested: \(stopRequested)")
        let refresh = onlineRefresh
        refresh?.cancel()
        onlineRefresh = nil
        onlineImages?.cancel()
        onlineImages = nil
        if let title = onlinePresenceTitle {
            onlinePresenceTitle = nil
            Task {
                await refresh?.value
                if !isPlaying { await online.gamePresence(title, playing: false) }
            }
        }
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
            lastExit = "The game stopped unexpectedly (status \(status)). Its log is in \(log.abbreviatedPath)."
        }
    }

    private static func stamp() -> String {
        let f = DateFormatter()
        f.dateFormat = "yyyyMMdd-HHmmss"
        return f.string(from: Date())
    }
}
