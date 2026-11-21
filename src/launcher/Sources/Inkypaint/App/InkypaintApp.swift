// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import AppKit
import SwiftUI

@main
enum LauncherMain {
    @MainActor static func main() {
        let args = Array(CommandLine.arguments.dropFirst())
        if args.first == "--prepare-dump" {
            guard args.count == 4, args[2] == "--data-dir" else {
                fputs("Usage: Inkypaint --prepare-dump DUMP --data-dir DATA\n", stderr)
                exit(2)
            }
            NSApplication.shared.setActivationPolicy(.prohibited)
            let model = AppModel(directTitle: Game.titleID, directData: URL(fileURLWithPath: args[3]))
            guard model.useDecryptedFolder(URL(fileURLWithPath: args[1]), remember: false) else {
                fputs("Choose a dump containing exefs/main and romfs.\n", stderr)
                exit(2)
            }
            model.prepare()
            Task { @MainActor in
                var last = ""
                while model.preparer.isRunning {
                    if model.preparer.detail != last {
                        last = model.preparer.detail
                        print(last)
                        fflush(stdout)
                    }
                    try? await Task.sleep(for: .seconds(1))
                }
                if case .done = model.preparer.phase { print(model.paths.managedApp.path); exit(0) }
                if case let .failed(message) = model.preparer.phase { fputs(message + "\n", stderr) }
                exit(1)
            }
            withExtendedLifetime(model) { RunLoop.main.run() }
            return
        }
        guard args.contains("--launch-game") else { InkypaintApp.main(); return }
        var values: [String: String] = [:]
        var i = 0
        while i < args.count {
            guard ["--launch-game", "--data-dir"].contains(args[i]), i + 1 < args.count,
                  values[args[i]] == nil else { fputs("Invalid direct launch arguments.\n", stderr); exit(2) }
            values[args[i]] = args[i + 1]; i += 2
        }
        guard let title = values["--launch-game"], ["0100C2500FC20000", "0400380020056000"].contains(title) else {
            fputs("Unknown game title ID.\n", stderr); exit(2)
        }
        NSApplication.shared.setActivationPolicy(.prohibited)
        let model = AppModel(directTitle: title, directData: values["--data-dir"].map { URL(fileURLWithPath: $0) })
        guard model.isPrepared else { fputs("Game is not prepared. Open Inkypaint to set it up.\n", stderr); exit(1) }
        model.onDirectExit = { exit($0) }
        model.play()
        guard model.isPlaying else { fputs((model.lastExit ?? "Game could not start.") + "\n", stderr); exit(1) }
        withExtendedLifetime(model) { RunLoop.main.run() }
    }
}

struct InkypaintApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate
    @State private var model = AppModel()

    var body: some Scene {
        Window("inkypaint", id: "main") {
            RootView()
                .environment(model)
                .frame(minWidth: 860, minHeight: 560)
        }
        .defaultSize(width: 1040, height: 660)
        .windowToolbarStyle(.unified)
        .commands {
            CommandGroup(replacing: .newItem) {}
            CommandMenu("Game") {
                Button("Play") { model.play() }
                    .keyboardShortcut("r")
                    .disabled(!model.isPrepared || model.isPlaying)
                Button("Quit Game") { model.stop() }
                    .keyboardShortcut(".")
                    .disabled(!model.isPlaying)
                Divider()
                Button("Show Game Folder") { model.paths.gameDir.revealInFinder() }
                    .disabled(!model.isPrepared)
                Button("Show Launcher Logs") { GamePaths.logs.revealInFinder() }
            }
            CommandGroup(after: .sidebar) {
                ForEach(Array(Pane.allCases.enumerated()), id: \.element) { i, pane in
                    Button(pane.title) { model.pane = pane }
                        .keyboardShortcut(KeyEquivalent(Character(String(i + 1))), modifiers: .command)
                }
            }
        }
    }
}

/// The app quits with its window. A game started from it is a process of its own and keeps running.
final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}
