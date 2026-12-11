// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import SwiftUI

struct PlayView: View {
    @Environment(AppModel.self) private var model
    @State private var bursts = 0
    @State private var showsShortcuts = false
    @State private var shortcuts = ShortcutsModel()
    @State private var steamAccount = ""
    @Namespace private var glass

    var body: some View {
        ZStack(alignment: .bottomLeading) {
            InkBackdrop()
                .backgroundExtensionEffect()

            VStack(alignment: .leading, spacing: 18) {
                Spacer(minLength: 0)
                header
                actions
                if model.isPrepared {
                    Button(L("Game shortcuts…")) { showsShortcuts = true }
                        .buttonStyle(.glass)
                }
                if model.isPrepared { summary }
                if let message = model.lastExit {
                    Label(message, systemImage: "exclamationmark.triangle.fill")
                        .font(.callout)
                        .padding(.horizontal, 14).padding(.vertical, 10)
                        .glassEffect(.regular.tint(.orange.opacity(0.3)), in: .capsule)
                }
            }
            .padding(36)
            .frame(maxWidth: 620, alignment: .leading)
        }
        .navigationTitle("")
        .sheet(isPresented: $showsShortcuts) {
            VStack(alignment: .leading, spacing: 16) {
                Text(L("Direct game shortcuts")).font(.title2.bold())
                Text(L("Start this game with your saved settings and LinkSol sign-in, without opening the launcher."))
                Button(L("Create desktop shortcut")) { shortcuts.desktop(model.paths) }
                Text(L("Exit Steam completely before adding a game.")).foregroundStyle(.secondary)
                Picker(L("Steam account"), selection: $steamAccount) {
                    Text(L("Choose an account")).tag("")
                    ForEach(shortcuts.accounts) { Text($0.label).tag($0.path) }
                    if !steamAccount.isEmpty && !shortcuts.accounts.contains(where: { $0.path == steamAccount }) {
                        Text(steamAccount).tag(steamAccount)
                    }
                }
                HStack {
                    Button(L("Choose account folder…")) { if let path = shortcuts.chooseAccount() { steamAccount = path } }
                    Button(L("Add to Steam")) { Task { await shortcuts.steam(model.paths, account: steamAccount) } }
                }
                Text(L("Artwork comes from Wikipedia/Wikimedia, bundled branding, or an image you choose.")).font(.callout).foregroundStyle(.secondary)
                Button(L("Choose artwork…")) { shortcuts.chooseArtwork(model.paths) }
                if !shortcuts.status.isEmpty { Text(shortcuts.status).font(.callout) }
                HStack { Spacer(); Button(L("Done")) { showsShortcuts = false }.keyboardShortcut(.cancelAction) }
            }
            .disabled(shortcuts.busy)
            .padding(28)
            .frame(width: 520)
            .onAppear { if shortcuts.accounts.count == 1 { steamAccount = shortcuts.accounts[0].path } }
        }
        .toolbar {
            ToolbarItem(placement: .primaryAction) {
                Button {
                    model.paths.gameDir.revealInFinder()
                } label: {
                    Label(L("Show Game Folder"), systemImage: "folder")
                }
                .disabled(!model.isPrepared)
            }
        }
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 8) {
                Text(L("VERSION %1", model.paths.version))
                    .font(.caption.weight(.heavy).monospaced())
                Text("·")
                Text(statusLine)
                    .font(.caption.weight(.semibold))
            }
            .foregroundStyle(.white.opacity(0.9))
            .padding(.horizontal, 12).padding(.vertical, 6)
            .glassEffect(.regular, in: .capsule)

            if let logo = Branding.logo {
                Image(nsImage: logo)
                    .resizable()
                    .interpolation(.high)
                    .aspectRatio(contentMode: .fit)
                    .frame(maxWidth: 440)
                    .shadow(color: .black.opacity(0.45), radius: 22, y: 10)
                    .padding(.leading, -12) // the splat's edge, not its letters, meets the margin
                    .accessibilityLabel(model.paths.name)
                    .accessibilityAddTraits(.isHeader)
            } else {
                Text(model.paths.name)
                    .font(.inkTitle(68))
                    .foregroundStyle(.white)
                    .rotationEffect(.degrees(-3), anchor: .leading)
                    .shadow(color: Ink.purple.opacity(0.8), radius: 0, x: 4, y: 4)
                    .shadow(color: .black.opacity(0.35), radius: 18, y: 8)
                    .accessibilityAddTraits(.isHeader)
            }
        }
    }

    private var statusLine: String {
        if model.isPlaying, let started = model.playStarted {
            return L("Playing since %1", started.formatted(date: .omitted, time: .shortened))
        }
        if !model.isPrepared { return L("Not set up yet") }
        if let last = model.lastPlayed { return L("Last played %1", last.formatted(.relative(presentation: .named))) }
        return L("Ready to play")
    }

    @ViewBuilder private var actions: some View {
        GlassEffectContainer(spacing: 12) {
            HStack(spacing: 12) {
                if !model.isPrepared {
                    Button {
                        model.pane = .files
                    } label: {
                        Label(L("Set Up Splatoon 3"), systemImage: "arrow.down.circle.fill")
                            .font(.title3.weight(.bold))
                            .padding(.horizontal, 10).padding(.vertical, 4)
                    }
                    .buttonStyle(.glassProminent)
                    .tint(Ink.purple)
                    .controlSize(.extraLarge)
                } else if model.isPlaying {
                    Label(L("Playing"), systemImage: "gamecontroller.fill")
                        .font(.title3.weight(.bold))
                        .padding(.horizontal, 22).padding(.vertical, 12)
                        .glassEffect(.regular.tint(Ink.lime.opacity(0.35)), in: .capsule)
                        .glassEffectID("play", in: glass)
                    Button(role: .destructive) {
                        model.stop()
                    } label: {
                        Label(L("Quit Game"), systemImage: "stop.fill")
                            .padding(.vertical, 4)
                    }
                    .buttonStyle(.glass)
                    .controlSize(.extraLarge)
                    .glassEffectID("stop", in: glass)
                } else {
                    Button {
                        bursts += 1
                        model.play()
                    } label: {
                        Label(L("Play"), systemImage: "play.fill")
                            .font(.title2.weight(.black))
                            .foregroundStyle(.black)
                            .padding(.horizontal, 26).padding(.vertical, 6)
                    }
                    .buttonStyle(.glassProminent)
                    .tint(Ink.lime)
                    .controlSize(.extraLarge)
                    .keyboardShortcut(.defaultAction)
                    .glassEffectID("play", in: glass)
                    .background(alignment: .center) { InkBurst(trigger: bursts) }

                    Button {
                        model.pane = .settings
                    } label: {
                        Image(systemName: "slider.horizontal.3")
                            .font(.title3.weight(.semibold))
                            .padding(.vertical, 6)
                    }
                    .buttonStyle(.glass)
                    .controlSize(.extraLarge)
                    .help(L("Settings"))
                    .glassEffectID("settings", in: glass)
                }
            }
        }
        .animation(.spring(response: 0.4, dampingFraction: 0.8), value: model.isPlaying)
    }

    private var summary: some View {
        GlassEffectContainer(spacing: 10) {
            HStack(spacing: 10) {
                Tile(title: L("Resolution"), value: model.settings.label("resolution"), symbol: "viewfinder")
                Tile(title: L("Frame rate"), value: model.settings.label("fps_limit"), symbol: "speedometer")
                Tile(title: L("Shaders"), value: model.settings.toggle(
                    SettingsCatalog.all.first { $0.key == "async_pipelines" }!) ? L("In the background") : L("Waited for"),
                     symbol: "sparkles")
                Tile(title: L("Online"), value: model.online.playsOnline ? "LinkSol" : L("Offline"), symbol: "globe")
            }
        }
    }
}

private struct Tile: View {
    var title: String
    var value: String
    var symbol: String

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Label(title, systemImage: symbol)
                .font(.caption.weight(.semibold))
                .foregroundStyle(.secondary)
            Text(value)
                .font(.callout.weight(.bold))
                .lineLimit(1)
                .minimumScaleFactor(0.8)
        }
        .padding(.horizontal, 14).padding(.vertical, 10)
        .frame(minWidth: 130, alignment: .leading)
        .glassEffect(.regular, in: .rect(cornerRadius: 16))
    }
}
