// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import SwiftUI

/// The game's settings that matter for playing, written into its .ini as they change. The rest are in the file itself
/// (Show Settings File) and, later, in the game's own menu.
struct SettingsView: View {
    @Environment(AppModel.self) private var model
    var inputPage = ""
    private var shownGroups: [SettingGroup] {
        let settings = model.settings
        return SettingsCatalog.groups.compactMap { group in
            let shown = group.settings.filter { settings.appliesToGame($0.key) }
            return shown.isEmpty ? nil : SettingGroup(title: group.title, symbol: group.symbol, settings: shown)
        }.filter { group in
            if inputPage == "keyboard" { return ["Keyboard and mouse", "Keys in menus"].contains(group.title) }
            if inputPage == "controller" { return group.title == "Controller input" }
            return !["Keyboard and mouse", "Keys in menus", "Controller input"].contains(group.title)
        }
    }
    @State private var confirmReset = false

    var body: some View {
        let settings = model.settings
        // the settings belong to the prepared game, but the language is there before setup: a player picks the
        // launcher's language for the setup screens too (the game's file is made with the first change)
        let ready = model.isPrepared || settings.exists
        Form {
            if !ready {
                Section {
                    ContentUnavailableView {
                        Label(L("Set Up the Game First"), systemImage: "slider.horizontal.3")
                    } description: {
                        Text(L("Settings belong to the prepared game."))
                    } actions: {
                        Button(L("Go to Game Files")) { model.pane = .files }
                            .buttonStyle(.glassProminent)
                            .tint(Ink.purple)
                    }
                }
            }
            if !inputPage.isEmpty { Button(L("Back to Settings")) { model.pane = .settings } }
            if inputPage == "controller" {
                Section {
                    Text(L("Start the game through Steam to use Steam Input layouts. For native gyro, use a controller that exposes motion sensors to SDL. If Steam presents it as a virtual Xbox controller without gyro, disable Steam Input for this game's shortcut, or use Steam's gyro-to-mouse layout with mouse aiming enabled."))
                        .foregroundStyle(.secondary)
                }
            }
            if model.isPlaying {
                Section {
                    Label(L("The game is running. Settings marked “next launch” apply when you start it again."),
                          systemImage: "info.circle")
                        .foregroundStyle(.secondary)
                }
            } else if !settings.exists {
                Section {
                    Label(L("The game writes its full settings file the first time it starts. These are saved for it."),
                          systemImage: "info.circle")
                        .foregroundStyle(.secondary)
                }
            }

            ForEach(shownGroups) { group in
                Section {
                    if group.title == "Graphics" {
                        HStack {
                            ForEach([LN("Performance"), LN("Balanced"), LN("Quality")], id: \.self) { preset in
                                Button(L(preset)) { settings.applyGraphicsPreset(preset) }
                            }
                        }
                        .disabled(!ready)
                        Text(L("Settings marked next launch need a restart. Change individual settings below."))
                            .font(.caption).foregroundStyle(.secondary)
                    }
                    if group.title == "Controls" {
                        Button(L("Change keyboard input")) { model.pane = .keyboardInput }.disabled(!ready)
                        Button(L("Change controller input")) { model.pane = .controllerInput }.disabled(!ready)
                    }
                    ForEach(group.settings) { def in
                        if def.key == "language" { languageRows(def, settings) } else { row(def, settings).disabled(!ready) }
                    }
                } header: {
                    HStack(spacing: 10) {
                        Image(systemName: group.symbol)
                            .foregroundStyle(Ink.purple)
                            .frame(width: 18)
                        Text(L(group.title))
                    }
                    .font(.headline)
                }
            }

            Section(L("Launcher")) {
                Toggle(isOn: Binding(get: { model.hideWhilePlaying }, set: { model.setHideWhilePlaying($0) })) {
                    Text(L("Hide the launcher while playing"))
                    Text(L("It comes back when the game quits."))
                }
            }

            Section {
                HStack {
                    Button(L("Show Settings File")) { settings.url.revealInFinder() }
                        .disabled(!settings.exists)
                    Spacer()
                    Button(L("Reset to Defaults"), role: .destructive) { confirmReset = true }
                        .disabled(!ready)
                }
                if let error = settings.error {
                    Label(error, systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
                }
            }
        }
        .formStyle(.grouped)
        .navigationTitle(inputPage == "keyboard" ? L("Keyboard input") : inputPage == "controller" ? L("Controller input") : L("Settings"))
        .confirmationDialog(L("Reset all game settings to their defaults?"), isPresented: $confirmReset) {
            Button(L("Reset"), role: .destructive) { settings.resetAll() }
        }
        .onAppear { settings.reload() }
    }

    @ViewBuilder
    private func row(_ def: SettingDef, _ settings: GameSettings) -> some View {
        switch def.kind {
        case .controllerMap:
            ForEach(SettingsCatalog.controllerControls, id: \.key) { control in
                Picker(L(control.title), selection: Binding(get: { settings.controllerValue(control.key) }, set: { settings.setControllerMapping(control.key, $0) })) {
                    ForEach(SettingsCatalog.controllerButtons, id: \.self) { Text($0).tag($0) }
                }
            }
        case .text:
            LabeledContent {
                TextField(L("Use profile name"), text: Binding(
                    get: { settings.value(def) },
                    set: { value in
                        guard value.utf8.count <= 32, !value.contains(where: { $0.isNewline }) else { return }
                        settings.set(def, value)
                    }))
                    .frame(maxWidth: 220)
            } label: {
                title(def)
            }
        case .toggle:
            Toggle(isOn: Binding(get: { settings.toggle(def) }, set: { settings.set(def, $0 ? "1" : "0") })) {
                title(def)
            }
            .tint(Ink.purple)
        case .networkAdapter:
            choice(def, settings, NetworkAdapter.choices())
        case .choice(let options):
            choice(def, settings, options)
        case .key(let fallback):
            LabeledContent {
                KeyCaptureField(current: settings.value(def), fallback: fallback) { settings.set(def, $0) }
            } label: {
                title(def)
            }
        }
    }

    /// The language rows of Display. Off (the default), one language for the launcher and the game. On, the game's
    /// language (next launch) and the launcher's (at once) apart. The launcher follows either at once
    /// (AppModel.launcherLanguageCode, RootView)
    @ViewBuilder
    private func languageRows(_ def: SettingDef, _ settings: GameSettings) -> some View {
        let custom = model.customLanguages
        Picker(selection: Binding(get: { settings.value(def) }, set: { settings.set(def, $0) })) {
            ForEach(SettingsCatalog.languages.indices, id: \.self) { i in
                Text(verbatim: SettingsCatalog.languages[i]).tag(String(i))
            }
            if Int(settings.value(def)).map({ !SettingsCatalog.languages.indices.contains($0) }) ?? true {
                Text(verbatim: settings.value(def)).tag(settings.value(def))
            }
        } label: {
            HStack(spacing: 6) {
                Text(custom ? L("Game language") : L(def.title))
                nextLaunchBadge
            }
            if !custom { Text(L(def.detail)) }
        }
        Toggle(isOn: Binding(get: { model.customLanguages }, set: { model.setCustomLanguages($0) })) {
            Text(L("Separate launcher and game languages"))
            Text(L("Off: the launcher uses the game language."))
        }
        .tint(Ink.purple)
        if custom {
            Picker(L("Launcher language"), selection: Binding(get: { model.launcherLanguage },
                                                              set: { model.setLauncherLanguage($0) })) {
                ForEach(SettingsCatalog.launcherLanguages, id: \.code) { language in
                    Text(verbatim: language.name).tag(language.code)
                }
            }
        }
    }

    private var nextLaunchBadge: some View {
        Text(L("next launch"))
            .font(.caption2.weight(.semibold))
            .foregroundStyle(.secondary)
            .padding(.horizontal, 6).padding(.vertical, 1)
            .background(.quaternary, in: .capsule)
    }

    @ViewBuilder
    private func choice(_ def: SettingDef, _ settings: GameSettings,
                        _ options: [(value: String, label: String)]) -> some View {
        Picker(selection: Binding(get: { settings.value(def) }, set: { settings.set(def, $0) })) {
            ForEach(options.indices, id: \.self) { i in Text(L(options[i].label)).tag(options[i].value) }
            // a value set in the file by hand (or an adapter not connected now) stays selectable
            if !options.contains(where: { $0.value == settings.value(def) }) {
                Text(settings.value(def)).tag(settings.value(def))
            }
        } label: {
            title(def)
        }
        .disabled(def.key == "fps_limit" && !settings.smoothMotionEnabled)
    }

    @ViewBuilder
    private func title(_ def: SettingDef) -> some View {
        HStack(spacing: 6) {
            Text(L(def.title))
            if def.nextLaunch { nextLaunchBadge }
        }
        if !def.detail.isEmpty { Text(L(def.detail)) }
    }
}
