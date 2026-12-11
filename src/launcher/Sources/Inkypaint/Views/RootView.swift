// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import AppKit
import SwiftUI

struct RootView: View {
    @Environment(AppModel.self) private var model
    /// The launcher's language: a change draws the whole window again (.id below), in the new language
    @ObservedObject private var localizer = Localizer.shared

    var body: some View {
        NavigationSplitView {
            List(selection: Binding<Pane?>(get: { model.pane == .keyboardInput || model.pane == .controllerInput ? .settings : model.pane }, set: { if let pane = $0 { model.pane = pane } })) {
                GameCard()
                ForEach(Pane.allCases.filter { $0 != .keyboardInput && $0 != .controllerInput }) { pane in
                    Label(pane.title, systemImage: pane.symbol)
                        .badge(badge(pane))
                        .tag(pane)
                }
            }
            .navigationSplitViewColumnWidth(min: 190, ideal: 210, max: 260)
            .safeAreaInset(edge: .bottom) { Wordmark().padding(16) }
        } detail: {
            switch model.pane {
            case .play: PlayView()
            case .online: OnlineView()
            case .settings: SettingsView()
            case .keyboardInput: SettingsView(inputPage: "keyboard")
            case .controllerInput: SettingsView(inputPage: "controller")
            case .mods: ModsView()
            case .files: FilesView()
            }
        }
        .id(localizer.code)
        .sheet(isPresented: Binding(get: { model.showsGameChooser }, set: { model.showsGameChooser = $0 })) {
            GameChooser().id(localizer.code)
        }
        .onChange(of: model.launcherLanguageCode, initial: true) { localizer.use(model.launcherLanguageCode) }
        .onAppear {
            // two games set up: ask which to play before showing either. One game goes straight to its menu
            if model.installedCount > 1 && !model.isPlaying { model.showsGameChooser = true }
        }
        .onChange(of: model.preparer.phase) { model.preparationChanged() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            model.refresh()
        }
    }

    private func badge(_ pane: Pane) -> Text? {
        if pane == .files, model.preparer.isRunning {
            return Text(model.preparer.percent ?? "…")
        }
        if pane == .online, !model.online.incoming.isEmpty { return Text("\(model.online.incoming.count)") }
        return nil
    }
}

/// The app's name in the sidebar, inked.
private struct Wordmark: View {
    @State private var showsReleaseNotes = false
    var body: some View {
        HStack(spacing: 8) {
            SplatMark(splat: .drip, color: Ink.purple, size: 30, angle: -18)
            Text("inkypaint")
                .font(.inkTitle(20))
            Circle().fill(Ink.lime).frame(width: 7, height: 7).offset(x: -6, y: 5)
            Spacer()
            Button(L("Release notes")) { showsReleaseNotes = true }
        }
        .sheet(isPresented: $showsReleaseNotes) { ReleaseNotesView() }
    }
}

private struct ReleaseNotesView: View {
    private struct Release: Decodable {
        let tag_name: String
        let body: String?
        let draft: Bool
    }

    @Environment(\.dismiss) private var dismiss
    @State private var releases: [Release] = []
    @State private var selection = ""
    @State private var status = L("Loading release notes…")

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(L("Release notes")).font(.title2.bold())
            if !releases.isEmpty {
                Picker(L("Version"), selection: $selection) {
                    ForEach(releases, id: \.tag_name) { release in
                        Text(release.tag_name).tag(release.tag_name)
                    }
                }
            }
            ScrollView {
                let notes = releases.first { $0.tag_name == selection }?.body ?? ""
                Text(notes.isEmpty ? (releases.isEmpty ? status : L("This release has no notes.")) : notes)
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            HStack {
                Spacer()
                Button(L("Close")) { dismiss() }.keyboardShortcut(.cancelAction)
            }
        }
        .padding(24)
        .frame(width: 600, height: 480)
        .task { await load() }
    }

    private func load() async {
        do {
            let pageSize = 50
            var page = 1
            while !Task.isCancelled {
                let url = URL(string: "https://git.doughston.dev/api/v1/repos/LinkSol-Network/Inkypaint/releases?limit=\(pageSize)&page=\(page)")!
                let (data, response) = try await URLSession.shared.data(from: url)
                guard (response as? HTTPURLResponse)?.statusCode == 200 else { throw URLError(.badServerResponse) }
                let batch = try JSONDecoder().decode([Release].self, from: data)
                releases.append(contentsOf: batch.filter { !$0.draft && !$0.tag_name.isEmpty })
                if selection.isEmpty { selection = releases.first?.tag_name ?? "" }
                if batch.count < pageSize { break }
                page += 1
            }
            status = L("No releases found.")
        } catch {
            status = L("Couldn’t load release notes. Close and reopen to retry.")
        }
    }
}

/// Each game's ink and one line about it
private func ink(for title: String) -> Color { title == Game.titleID ? Ink.lime : Color.orange }
private func line(for title: String) -> String {
    title == Game.titleID
        ? L("Turf wars, Salmon Run and the Splatfests, online on LinkSol.")
        : L("The single-player expedition. Experimental: it needs your decrypted dump.")
}

/// The sidebar's game card: which game this is, and the way to the chooser.
private struct GameCard: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        let busy = model.isPlaying || model.preparer.isRunning
        Button { model.showsGameChooser = true } label: {
            HStack(spacing: 10) {
                SplatMark(splat: model.paths.isRaiders ? .streak : .burst, color: ink(for: model.paths.titleID), size: 30)
                VStack(alignment: .leading, spacing: 0) {
                    Text(model.paths.name).font(.headline).lineLimit(1)
                    Text(model.isPrepared ? model.paths.version : L("Not set up"))
                        .font(.caption).foregroundStyle(.secondary)
                }
                Spacer()
                Image(systemName: "chevron.up.chevron.down").font(.caption).foregroundStyle(.secondary)
            }
            .padding(.vertical, 4)
        }
        .buttonStyle(.plain)
        .disabled(busy)
        .opacity(busy ? 0.6 : 1)
        .accessibilityLabel(L("Game: %1. Choose another game", model.paths.name))
    }
}

/// The game chooser: one card for each game. A game that is set up plays from here, one that is not goes to Game
/// Files to be set up. Choosing the game that is already selected closes it.
private struct GameChooser: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        VStack(alignment: .leading, spacing: 18) {
            VStack(alignment: .leading, spacing: 4) {
                Text(L("Choose your game")).font(.inkTitle(30))
                Text(model.installedCount > 1 ? L("Both games are set up. Pick what to play.") : L("Pick a game to play or to set up."))
                    .foregroundStyle(.secondary)
            }
            HStack(spacing: 16) {
                ForEach(model.games) { game in card(game) }
            }
        }
        .padding(28)
        .frame(minWidth: 620)
        .onExitCommand { model.showsGameChooser = false }
    }

    private func card(_ game: AppModel.GameEntry) -> some View {
        let tint = ink(for: game.titleID)
        return VStack(alignment: .leading, spacing: 6) {
            Text(game.installed ? L("Ready to play") : L("Not set up"))
                .font(.caption.weight(.bold))
                .padding(.horizontal, 9).padding(.vertical, 3)
                .background((game.installed ? Ink.lime.opacity(0.22) : Color.white.opacity(0.12)), in: Capsule())
                .foregroundStyle(game.installed ? Ink.lime : Color.secondary)
            Spacer(minLength: 40)
            Text(game.name).font(.title2.bold())
            Text(game.version).font(.caption).foregroundStyle(.secondary)
            Text(line(for: game.titleID)).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            Button(game.installed ? (game.selected ? L("Continue") : L("Play")) : L("Set up")) { choose(game) }
                .buttonStyle(.borderedProminent)
                .tint(tint)
                .padding(.top, 8)
        }
        .padding(22)
        .frame(maxWidth: .infinity, minHeight: 250, alignment: .leading)
        .background {
            ZStack(alignment: .topTrailing) {
                RoundedRectangle(cornerRadius: 22).fill(tint.opacity(0.14))
                SplatMark(splat: game.titleID == Game.titleID ? .burst : .streak, color: tint.opacity(0.35), size: 150,
                          angle: game.titleID == Game.titleID ? -14 : 24)
                    .offset(x: 18, y: -18)
            }
            .clipShape(RoundedRectangle(cornerRadius: 22))
        }
        .overlay(RoundedRectangle(cornerRadius: 22).stroke(game.selected ? tint : tint.opacity(0.4), lineWidth: game.selected ? 2 : 1))
        .contentShape(RoundedRectangle(cornerRadius: 22))
        .onTapGesture { choose(game) }
        .accessibilityElement(children: .combine)
        .accessibilityAddTraits(.isButton)
    }

    private func choose(_ game: AppModel.GameEntry) {
        if !game.selected {
            model.selectGame(game.titleID)
        } else if !game.installed {
            model.pane = .files
        }
        model.showsGameChooser = false
    }
}
