// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import AppKit
import SwiftUI
import UniformTypeIdentifiers

/// Setting the game up: the dumps and keys to start from, where it goes, then extracting and recompiling it. Once it
/// is ready, where it is and what can be done with it.
struct FilesView: View {
    @Environment(AppModel.self) private var model
    @State private var folderError: String?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                hero
                if model.preparer.phase == .idle { OptimizationCard() }
                if model.preparer.isRunning || model.preparer.phase != .idle {
                    PrepareProgress()
                } else if model.isPrepared {
                    ReadyCard()
                } else if model.paths.isRaiders {
                    raidersSetup
                } else {
                    SetupSteps()
                }
                if !model.preparer.isRunning {
                    GlassCard {
                        VStack(alignment: .leading, spacing: 10) {
                            Text(L("Installation folder")).font(.headline)
                            Text(model.paths.data.abbreviatedPath).font(.callout.monospaced()).textSelection(.enabled)
                            Text(L("New installations use Application Support so replacing the launcher or source checkout keeps your game."))
                                .font(.caption).foregroundStyle(.secondary)
                            Button(L("Use an Existing Data Folder…")) {
                                let panel = NSOpenPanel()
                                panel.canChooseDirectories = true
                                panel.canChooseFiles = false
                                panel.allowsMultipleSelection = false
                                if panel.runModal() == .OK, let url = panel.url {
                                    model.useDataFolder(url)
                                    folderError = model.isPrepared ? nil : L("No complete installation for %1 here. Choose the data, recompiled, or title folder.", model.paths.name)
                                }
                            }
                            .disabled(model.isPlaying)
                            if let folderError { Text(folderError).foregroundStyle(.orange) }
                        }
                    }
                }
                if model.isPrepared && !model.paths.isRaiders && model.preparer.phase == .idle {
                    OptionalDlcCard()
                }
            }
            .padding(28)
            .frame(maxWidth: 760)
            .frame(maxWidth: .infinity)
        }
        .background { SetupBackdrop() }
        .navigationTitle(L("Game Files"))
        .sheet(isPresented: Binding(get: { model.setupStep == .askingOnline }, set: { if !$0 { model.cancelSetup() } })) {
            OnlineFirstSheet()
        }
    }

    private var raidersSetup: some View {
        GlassCard {
            VStack(alignment: .leading, spacing: 14) {
                Text(L("Decrypted Raiders files")).font(.headline)
                Text((model.paths.sourcePackage ?? model.paths.work).abbreviatedPath).textSelection(.enabled)
                Button(L("Choose folder…")) {
                    let panel = NSOpenPanel()
                    panel.canChooseDirectories = true
                    panel.canChooseFiles = false
                    panel.allowsMultipleSelection = false
                    if panel.runModal() == .OK, let url = panel.url {
                        folderError = model.useDecryptedFolder(url) ? nil : L("Choose the folder containing exefs/main and the romfs directory.")
                    }
                }
                Button(L("Choose NUP…")) {
                    let panel = NSOpenPanel()
                    panel.allowedContentTypes = [UTType(filenameExtension: "nup") ?? .data]
                    panel.canChooseDirectories = false
                    panel.allowsMultipleSelection = false
                    if panel.runModal() == .OK, let url = panel.url {
                        folderError = model.useNupFile(url) ? nil : L("Choose a readable NUP v1 file. Full validation runs during preparation.")
                    }
                }
                Text(L("NUP files are verified and extracted before compiling. Keep space for the extracted game as well as the package."))
                    .font(.callout).foregroundStyle(.secondary)
                if let folderError { Text(folderError).foregroundStyle(.red) }
                Button(L("Prepare Splatoon Raiders")) { model.requestPrepare() }
                    .disabled(!model.paths.isExtracted && model.paths.sourcePackage == nil)
            }
        }
    }

    private var hero: some View {
        HStack(alignment: .center, spacing: 16) {
            SplatMark(splat: .burst, color: Ink.purple, size: 74, angle: -12)
                .overlay { Image(systemName: "externaldrive.fill").font(.title2).foregroundStyle(.white) }
            VStack(alignment: .leading, spacing: 4) {
                Text(model.isPrepared ? L("%1 is ready", model.paths.name) : L("Set up %1", model.paths.name))
                    .font(.inkTitle(30))
                Text(model.isPrepared
                     ? L("Recompiled for Apple silicon, from your own copy of the game.")
                     : model.paths.isRaiders ? L("Choose a decrypted folder or NUP package. No decryption keys are needed.")
                     : L("inkypaint turns your copy of the game into an app for this Mac. You need the game, its 12.0.1 update and your console's keys."))
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.bottom, 4)
    }
}

/// The recompile's level for the game's code (AppModel.recompileOptimization): a stepped slider from the fastest
/// recompile to the fastest game.
private struct OptimizationCard: View {
    @Environment(AppModel.self) private var model
    private static let words = [LN("O0: the fastest recompile, the slowest game"),
                                LN("O1: a quick recompile with some optimization"),
                                LN("O2: a balanced recompile and game"), LN("O3: the fastest game, the slowest recompile")]

    var body: some View {
        GlassCard {
            VStack(alignment: .leading, spacing: 10) {
                Text(L("Recompile optimization")).font(.headline)
                Text(L("How hard the recompiler works on the game's code. A higher level takes longer to recompile and makes the game faster. The level applies when the game is recompiled next."))
                    .font(.callout).foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                HStack(spacing: 12) {
                    Text(L("Faster recompile")).font(.caption).foregroundStyle(.secondary)
                    Slider(value: Binding(get: { Double(model.recompileOptimization) },
                                          set: { model.setRecompileOptimization(Int($0.rounded())) }),
                           in: 0...3, step: 1)
                        .disabled(model.recompileProfileTiers)
                        .opacity(model.recompileProfileTiers ? 0.4 : 1)
                        .accessibilityLabel(L("Recompile optimization"))
                    Text(L("Faster game")).font(.caption).foregroundStyle(.secondary)
                }
                HStack(spacing: 0) { // the track's labels, each under its step
                    ForEach(0..<4, id: \.self) { level in
                        Text("O\(level)").font(.caption2).foregroundStyle(.secondary)
                        if level < 3 { Spacer() }
                    }
                }
                Text(L(Self.words[model.recompileOptimization])).font(.callout)
                Toggle(isOn: Binding(get: { model.recompileProfileTiers },
                                     set: { model.setRecompileProfileTiers($0) })) {
                    Text(L("Profile-guided AOT tiers"))
                    Text(L("At O2 with a layout profile, compiles the functions the profile ranks first at O2 and the rest at O1, so the recompile ends sooner."))
                        .font(.caption).foregroundStyle(.secondary)
                }
                .toggleStyle(.switch)
                Toggle(isOn: Binding(get: { model.recompileBranchProfiles },
                                     set: { model.setRecompileBranchProfiles($0) })) {
                    Text(L("Measured branch profiles"))
                    Text(L("Uses the branch counts that match this build, so LLVM favors the paths the game takes. Off compiles without the weights."))
                        .font(.caption).foregroundStyle(.secondary)
                }
                .toggleStyle(.switch)
            }
        }
    }
}

/// A quieter backdrop than Play's: two splats in the corners, under everything.
private struct SetupBackdrop: View {
    var body: some View {
        GeometryReader { geo in
            ZStack {
                SplatMark(splat: .streak, color: Ink.purple.opacity(0.18), size: 380, angle: 20)
                    .position(x: geo.size.width - 60, y: 70)
                SplatMark(splat: .drip, color: Ink.lime.opacity(0.14), size: 260, angle: -10)
                    .position(x: 40, y: geo.size.height - 40)
            }
        }
        .ignoresSafeArea()
    }
}

// MARK: - setup

private struct SetupSteps: View {
    @Environment(AppModel.self) private var model
    @State private var importing: Import?
    @State private var pending: Import? // what was asked for, kept past the panel's dismissal
    @State private var dataMessage: String?

    enum Slot { case base, update, prodKeys, titleKeys }
    /// What the open panel is choosing: one file picker serves them all (two on one view would fight)
    enum Import {
        case file(Slot), scanFolder, dataFolder
        var types: [UTType] {
            switch self {
            case .file: [.data]
            case .scanFolder, .dataFolder: [.folder]
            }
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            GlassCard {
                VStack(alignment: .leading, spacing: 14) {
                    stepTitle(1, L("The game"), done: model.sources.base != nil && model.sources.update != nil)
                    FileRow(title: "Splatoon 3", hint: L("The base game's NSP (%1)", "0100C2500FC20000"), url: model.sources.base) {
                        ask(.file(.base))
                    }
                    FileRow(title: L("Update %1", "12.0.1"), hint: L("The update's NSP (%1)", "0100C2500FC20800, v2883584"),
                            url: model.sources.update) { ask(.file(.update)) }
                }
            }
            GlassCard {
                VStack(alignment: .leading, spacing: 14) {
                    stepTitle(2, L("Your keys"), done: model.sources.prodKeys != nil)
                    FileRow(title: "prod.keys", hint: L("Dumped from your console"), url: model.sources.prodKeys) {
                        ask(.file(.prodKeys))
                    }
                    FileRow(title: "title.keys", hint: L("Optional"), url: model.sources.titleKeys) {
                        ask(.file(.titleKeys))
                    }
                }
            }
            GlassCard {
                VStack(alignment: .leading, spacing: 10) {
                    stepTitle(3, L("Where it goes"), done: true)
                    HStack {
                        Image(systemName: "folder.fill").foregroundStyle(Ink.purple)
                        Text(model.paths.data.abbreviatedPath).font(.callout.monospaced()).lineLimit(1)
                            .truncationMode(.middle)
                        Spacer()
                        Button(L("Change…")) { ask(.dataFolder) }
                            .buttonStyle(.glass)
                    }
                    Text(spaceLine).font(.caption).foregroundStyle(.secondary)
                }
            }

            HStack(spacing: 12) {
                Button {
                    model.requestPrepare()
                } label: {
                    Label(L("Prepare Splatoon 3"), systemImage: "wand.and.stars")
                        .font(.title3.weight(.bold))
                        .padding(.horizontal, 10).padding(.vertical, 4)
                }
                .buttonStyle(.glassProminent)
                .tint(Ink.purple)
                .controlSize(.extraLarge)
                .disabled((!model.sources.isComplete && !model.paths.isExtracted) || model.setupStep != .idle)

                Button(L("Find in a Folder…")) { ask(.scanFolder) }
                    .buttonStyle(.glass)
                    .controlSize(.large)
                Spacer()
            }
            if model.setupStep == .downloadingPatches {
                HStack(spacing: 8) {
                    ProgressView().controlSize(.small)
                    Text(L("Downloading LinkSol's patches, so the game is prepared with them…")).font(.callout)
                }
            }
            Text(L("About 30 minutes on an M2, and 13 GB of disk. The Mac stays usable meanwhile."))
                .font(.caption)
                .foregroundStyle(.secondary)

            Divider().padding(.vertical, 6)
            VStack(alignment: .leading, spacing: 6) {
                Text(L("Prepared the game with inkypaint.sh already?")).font(.headline)
                Text(L("Choose its data folder (local/data in your inkypaint checkout) to play it from here."))
                    .font(.callout).foregroundStyle(.secondary)
                Button(L("Use an Existing Data Folder…")) { ask(.dataFolder) }
                    .buttonStyle(.glass)
                if let dataMessage { Text(dataMessage).font(.callout).foregroundStyle(.orange) }
            }
        }
        .dropDestination(for: URL.self) { urls, _ in
            for url in urls {
                if url.hasDirectoryPath { model.sources.scan(folder: url) } else { model.sources.take(url) }
            }
            return true
        }
        .fileImporter(isPresented: Binding(get: { importing != nil }, set: { if !$0 { importing = nil } }),
                      allowedContentTypes: importing?.types ?? [.data]) { result in
            guard case .success(let url) = result, let what = pending else { return }
            pending = nil
            switch what {
            case .file(.base): model.sources.base = url
            case .file(.update): model.sources.update = url
            case .file(.prodKeys): model.sources.prodKeys = url
            case .file(.titleKeys): model.sources.titleKeys = url
            case .scanFolder: model.sources.scan(folder: url)
            case .dataFolder:
                model.useDataFolder(url)
                dataMessage = model.isPrepared ? nil : L("No prepared game there yet: preparing puts it in this folder.")
            }
        }
    }

    private func ask(_ what: Import) {
        pending = what
        importing = what
    }

    private var spaceLine: String {
        let free = (model.paths.data.freeSpace ?? GamePaths.appSupport.deletingLastPathComponent().freeSpace)
        guard let free else { return L("Needs about 13 GB.") }
        let fmt = ByteCountFormatter.string(fromByteCount: free, countStyle: .file)
        return L("Needs about 13 GB, %1 free.", fmt)
    }

    private func stepTitle(_ n: Int, _ title: String, done: Bool) -> some View {
        HStack(spacing: 12) {
            StepBadge(number: n, done: done)
            Text(title).font(.title3.weight(.bold))
        }
    }
}

private struct FileRow: View {
    var title: String
    var hint: String
    var url: URL?
    var choose: () -> Void

    var body: some View {
        HStack(spacing: 12) {
            Image(systemName: url == nil ? "doc.badge.plus" : "checkmark.circle.fill")
                .font(.title3)
                .foregroundStyle(url == nil ? AnyShapeStyle(.secondary) : AnyShapeStyle(Ink.lime))
                .frame(width: 26)
            VStack(alignment: .leading, spacing: 2) {
                Text(title).font(.body.weight(.semibold))
                Text(url?.lastPathComponent ?? hint)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            Spacer()
            Button(url == nil ? L("Choose…") : L("Change…"), action: choose)
                .buttonStyle(.glass)
        }
    }
}

// MARK: - preparing

private struct PrepareProgress: View {
    @Environment(AppModel.self) private var model
    @State private var showLog = false

    var body: some View {
        let p = model.preparer
        VStack(alignment: .leading, spacing: 14) {
            GlassCard(tint: tint) {
                VStack(alignment: .leading, spacing: 14) {
                    HStack(spacing: 12) {
                        StepBadge(number: p.phase == .recompiling ? 2 : 1, color: Ink.magenta,
                                  done: p.phase == .done)
                        VStack(alignment: .leading, spacing: 2) {
                            Text(title).font(.title3.weight(.bold))
                            Text(p.detail).font(.callout).foregroundStyle(.secondary)
                        }
                        Spacer()
                        if let percent = p.percent {
                            Text(percent)
                                .font(.inkTitle(26))
                                .monospacedDigit()
                        }
                    }
                    if p.isRunning {
                        if p.percent != nil {
                            ProgressView(value: p.fraction).tint(Ink.lime)
                        } else {
                            ProgressView().controlSize(.small).tint(Ink.lime)
                        }
                        if let started = p.started {
                            Text(L("Started %1. You can leave this running.", started.formatted(date: .omitted, time: .shortened)))
                                .font(.caption).foregroundStyle(.secondary)
                        }
                    }
                    if case .failed(let why) = p.phase {
                        Text(why).foregroundStyle(.orange).textSelection(.enabled)
                    }
                    HStack {
                        if p.isRunning {
                            Button(L("Stop"), role: .cancel) { p.cancel() }.buttonStyle(.glass)
                        } else if p.phase == .done {
                            Button {
                                p.reset()
                                model.refresh()
                                model.pane = .play
                            } label: {
                                Label(L("Play Splatoon 3"), systemImage: "play.fill").font(.headline).foregroundStyle(.black)
                            }
                            .buttonStyle(.glassProminent)
                            .tint(Ink.lime)
                            .controlSize(.large)
                        } else {
                            Button(L("Try Again")) {
                                if p.installingDlc { p.retryDlc() } else { model.prepare() }
                            }.buttonStyle(.glassProminent).tint(Ink.purple)
                            Button(L("Back")) { p.reset() }.buttonStyle(.glass)
                        }
                        Spacer()
                        Toggle(L("Details"), isOn: $showLog).toggleStyle(.button).buttonStyle(.glass)
                    }
                }
            }
            if showLog { LogConsole(lines: p.log) }
        }
    }

    private var tint: Color? {
        switch model.preparer.phase {
        case .done: Ink.lime
        case .failed: .orange
        default: nil
        }
    }

    private var title: String {
        switch model.preparer.phase {
        case .idle: L("Getting ready")
        case .extracting: L("Extracting the game")
        case .recompiling: L("Recompiling for Apple silicon")
        case .installingDlc: L("Installing optional DLC")
        case .done: L("All done")
        case .failed: L("Preparing stopped")
        }
    }
}

private struct OptionalDlcCard: View {
    @Environment(AppModel.self) private var model
    @State private var choosing = false
    @State private var slot = "dlc"
    @State private var message = ""

    var body: some View {
        GlassCard {
            VStack(alignment: .leading, spacing: 12) {
                Text(L("DLC (optional)")).font(.headline)
                Text(L("Install your own Expansion Pass DLC packages, one at a time. No recompile needed. The base game works without them. DLC gameplay is untested."))
                    .font(.callout).foregroundStyle(.secondary)
                HStack {
                    Button(L("Choose prod.keys…")) { slot = "prodKeys"; choosing = true }
                    Text(model.sources.prodKeys?.lastPathComponent ?? L("Use existing keys"))
                        .font(.caption).foregroundStyle(.secondary)
                }
                HStack {
                    Button(L("Choose title.keys…")) { slot = "titleKeys"; choosing = true }
                    Text(model.sources.titleKeys?.lastPathComponent ?? L("Optional"))
                        .font(.caption).foregroundStyle(.secondary)
                }
                Button(L("Install DLC…")) { slot = "dlc"; choosing = true }
                    .buttonStyle(.glassProminent).tint(Ink.purple)
                    .disabled(model.isPlaying || model.setupStep != .idle)
                if !message.isEmpty { Text(message).foregroundStyle(.orange) }
            }
        }
        .fileImporter(isPresented: $choosing, allowedContentTypes: [.data]) { result in
            switch result {
            case .success(let url):
                if slot == "prodKeys" { model.sources.prodKeys = url }
                else if slot == "titleKeys" { model.sources.titleKeys = url }
                else if !model.isPlaying && model.setupStep == .idle {
                    model.preparer.installDlc(url, sources: model.sources, paths: model.paths)
                }
            case .failure(let error): message = error.localizedDescription
            }
        }
    }
}

private struct LogConsole: View {
    var lines: [String]

    var body: some View {
        ScrollViewReader { proxy in
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 1) {
                    ForEach(lines.indices, id: \.self) { i in
                        Text(lines[i]).font(.caption.monospaced()).textSelection(.enabled).id(i)
                    }
                }
                .padding(12)
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .frame(height: 220)
            .background(.black.opacity(0.35), in: .rect(cornerRadius: 16))
            .onChange(of: lines.count) { proxy.scrollTo(lines.count - 1, anchor: .bottom) }
        }
    }
}

// MARK: - ready

private struct ReadyCard: View {
    @Environment(AppModel.self) private var model
    @State private var choosingData = false
    @State private var confirmRecompile = false
    @State private var confirmSupportLogs = false
    @State private var sendingSupportLogs = false
    @State private var supportLogResult = ""
    @State private var saveLocationError: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            GlassCard {
                VStack(alignment: .leading, spacing: 10) {
                    Text(L("Recompile")).font(.headline)
                    Text(L("After an update of inkypaint that changes how games are translated, recompile the game from its extraction. Compilation time depends on the game and your computer."))
                        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    HStack {
                        Button(L("Recompile…")) { confirmRecompile = true }.buttonStyle(.glass)
                            .disabled(!model.paths.isExtracted || model.setupStep != .idle)
                        if model.setupStep == .downloadingPatches {
                            ProgressView().controlSize(.small)
                            Text(L("Downloading LinkSol's patches…")).font(.callout).foregroundStyle(.secondary)
                        }
                        Button(L("Use Another Data Folder…")) { choosingData = true }.buttonStyle(.glass)
                    }
                }
            }
            GlassCard(tint: Ink.lime) {
                VStack(alignment: .leading, spacing: 12) {
                    LabeledContent(L("Game"), value: "\(model.paths.name) \(model.paths.version)")
                    LabeledContent(L("Data folder")) {
                        Text(model.paths.data.abbreviatedPath).font(.callout.monospaced()).lineLimit(1)
                            .truncationMode(.middle)
                    }
                    HStack {
                        Button(L("Show in Finder")) { model.paths.gameDir.revealInFinder() }.buttonStyle(.glass)
                        Button(L("Show Game Log")) { model.paths.gameLog.revealInFinder() }.buttonStyle(.glass)
                        Spacer()
                    }
                    Button(L("Show Save Location")) {
                        saveLocationError = nil
                        let layout = IniFile.load(model.paths.settings).value("save_layout") ?? "global"
                        for folder in model.paths.saveDirectories(layout: layout) {
                            var isDirectory: ObjCBool = false
                            guard FileManager.default.fileExists(atPath: folder.path, isDirectory: &isDirectory),
                                  isDirectory.boolValue else {
                                saveLocationError = L("No save folder yet. The game will store saves at %1.", folder.abbreviatedPath)
                                break
                            }
                            if !NSWorkspace.shared.open(folder) {
                                saveLocationError = L("Couldn't open %1 in Finder.", folder.abbreviatedPath)
                                break
                            }
                        }
                    }
                    .buttonStyle(.glass)
                    .help(L("Open existing saves in Finder, including saves kept in the older per-game layout."))
                    if let saveLocationError {
                        Text(saveLocationError).font(.callout).foregroundStyle(.orange).textSelection(.enabled)
                    }
                    Button(L("Send Logs to LinkSol Support…")) { confirmSupportLogs = true }
                        .disabled(!model.online.isSignedIn || model.isPlaying || sendingSupportLogs)
                        .confirmationDialog(L("Send logs to LinkSol support?"), isPresented: $confirmSupportLogs) {
                            Button(L("Send Logs")) {
                                sendingSupportLogs = true
                                Task {
                                    supportLogResult = await model.uploadSupportLogs()
                                    sendingSupportLogs = false
                                }
                            }
                        } message: {
                            Text(L("Send the selected game's latest diagnostic logs with your LinkSol username. Logs may include local paths and system information."))
                        }
                    if !model.online.isSignedIn { Text(L("Sign in to LinkSol to send logs.")).font(.caption) }
                    if !supportLogResult.isEmpty { Text(supportLogResult).font(.caption) }
                }
            }
        }
        .fileImporter(isPresented: $choosingData, allowedContentTypes: [.folder]) { result in
            if case .success(let url) = result { model.useDataFolder(url) }
        }
        .confirmationDialog(RecompileQuestion.title(model.paths.name), isPresented: $confirmRecompile) {
            Button(L("Recompile")) { model.requestPrepare() }
            Button(L("Cancel"), role: .cancel) {}
        } message: {
            Text(RecompileQuestion.message(prepared: model.isPrepared))
        }
    }
}

/// Before a preparation with no LinkSol account: online play's patches are compiled into the game, so signing in now
/// puts them in this preparation, where signing in afterwards meant preparing the game a second time
private struct OnlineFirstSheet: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text(L("Play online?")).font(.title2.weight(.bold))
            Text(L("Online play goes through LinkSol, which patches the game. Sign in now and the patches go into this preparation. Signing in later means preparing the game a second time."))
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            SignInCard()
            if let error = model.online.error {
                Text(error).font(.callout).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true)
            }
            HStack {
                Button(L("Cancel"), role: .cancel) { model.cancelSetup() }
                    .keyboardShortcut(.cancelAction)
                Spacer()
                Button(L("Set Up Without Online")) { model.prepareOffline() }
                    .buttonStyle(.glass)
            }
        }
        .padding(24)
        .frame(width: 540)
        .onChange(of: model.online.isSignedIn) { _, signedIn in
            if signedIn { Task { await model.prepareWithPatches() } }
        }
    }
}
