// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import SwiftUI

/// What every Recompile button asks before anything changes: the old code is deleted as the recompile starts.
enum RecompileQuestion {
    static func title(_ name: String) -> String { L("Are you sure you want to recompile %1?", name) }
    static func message(prepared: Bool) -> String {
        let wait = L("The game can't be played until it finishes, which can take a while.")
        guard prepared else { return wait }
        return L("The old recompiled game is deleted now, and the new one is recompiled in its place. Your saves, mods and settings stay.") + " " + wait
    }
}

/// A button that recompiles the game's code (AppModel.recompile) only after the player says yes. Cancel changes nothing.
/// Its style, tint and disabled state come from the modifiers on it, as a plain Button's do.
struct RecompileButton: View {
    @Environment(AppModel.self) private var model
    let title: String
    @State private var asking = false

    init(_ title: String) { self.title = title }

    var body: some View {
        Button(title) { asking = true }
            .confirmationDialog(RecompileQuestion.title(model.paths.name), isPresented: $asking) {
                Button(L("Recompile")) { model.recompile() }
                Button(L("Cancel"), role: .cancel) {}
            } message: {
                Text(RecompileQuestion.message(prepared: model.isPrepared))
            }
    }
}
