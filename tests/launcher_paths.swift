// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import Foundation

@main
struct PathsTest {
    static func main() throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? fm.removeItem(at: root) }
        let data = root.appendingPathComponent("data", isDirectory: true)
        let title = "0400380020056000"
        let game = GamePaths(data: data, titleID: title)
        try fm.createDirectory(at: game.gameDir, withIntermediateDirectories: true)
        try Data("runtime".utf8).write(to: game.executable)
        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: game.executable.path)
        precondition(!game.isPrepared) // runtime alone is an incomplete installation
        try Data("module".utf8).write(to: game.gameDir.appendingPathComponent("\(title)_code.so"))
        precondition(!game.isPrepared)
        let exefs = game.gameDir.appendingPathComponent("\(title)_data/exefs")
        try fm.createDirectory(at: exefs, withIntermediateDirectories: true)
        try Data("main".utf8).write(to: exefs.appendingPathComponent("main"))
        precondition(game.isPrepared && GamePaths.looksPrepared(data))
        for url in [data, game.recompiled, game.gameDir] {
            precondition(GamePaths.dataRoot(url) == data)
            precondition(GamePaths.looksPrepared(url))
        }
        let missing = root.appendingPathComponent("deleted-checkout/local/data")
        precondition(GamePaths.resolveData(saved: missing, titleID: title, candidates: [data]) == data)
        precondition(GamePaths.resolveData(saved: game.gameDir, titleID: title, candidates: []) == data)
        precondition(GamePaths.resolveData(saved: missing, titleID: title, candidates: []) == GamePaths.defaultData)
        // An explicitly chosen empty destination stays selected for a new installation.
        let empty = root.appendingPathComponent("empty", isDirectory: true)
        try fm.createDirectory(at: empty, withIntermediateDirectories: true)
        precondition(GamePaths.resolveData(saved: empty, titleID: title, candidates: [data]) == empty)
        // Save discovery follows the runtime's layout fallback without creating or moving saves.
        let runtimeData = root.appendingPathComponent("scarletnx", isDirectory: true)
        let global = runtimeData.appendingPathComponent("save", isDirectory: true)
        func saves(_ layout: String = "global") -> [URL] {
            game.saveDirectories(layout: layout, userData: runtimeData)
        }
        let legacy = game.gameDir.appendingPathComponent("\(title)_data/save", isDirectory: true)
        precondition(game.sharedSaveDirectory(userData: runtimeData) == global)
        let portableData = root.appendingPathComponent(".scarletnx", isDirectory: true)
        let portable = GamePaths(data: portableData)
        precondition(portable.sharedSaveDirectory(userData: runtimeData) == portableData.appendingPathComponent("save", isDirectory: true))
        let runtimeInstall = GamePaths(data: runtimeData)
        precondition(runtimeInstall.sharedSaveDirectory(userData: runtimeData) == global)
        precondition(saves() == [global])
        precondition(saves("game") == [legacy])
        precondition(!fm.fileExists(atPath: global.path) && !fm.fileExists(atPath: legacy.path))
        let oldUser = legacy.appendingPathComponent("user", isDirectory: true)
        try fm.createDirectory(at: oldUser, withIntermediateDirectories: true)
        try Data("save".utf8).write(to: oldUser.appendingPathComponent("fixture"))
        precondition(saves() == [legacy])
        let otherGame = global.appendingPathComponent("user.fixture/\(Game.titleID)", isDirectory: true)
        try fm.createDirectory(at: otherGame, withIntermediateDirectories: true)
        try Data("other".utf8).write(to: otherGame.appendingPathComponent("fixture"))
        precondition(saves() == [legacy]) // another title's shared saves are not this game's
        let sharedUser = global.appendingPathComponent("user.fixture/\(title)", isDirectory: true)
        try fm.createDirectory(at: sharedUser, withIntermediateDirectories: true)
        try Data("save".utf8).write(to: sharedUser.appendingPathComponent("fixture"))
        precondition(saves() == [global, legacy])
        precondition(saves("game") == [legacy, global])
        try fm.removeItem(at: legacy)
        precondition(saves("game") == [global])
        let splatoon = GamePaths(data: data)
        precondition(splatoon.saveDirectories(userData: runtimeData) == [global])
        let package = root.appendingPathComponent("Raiders.nup")
        try Data([0x4e, 0x55, 0x50, 1]).write(to: package)
        var nup = GamePaths(data: data, titleID: title, sourcePackage: package)
        let oldWork = nup.work
        precondition(oldWork.path.contains("work/raiders-nup/"))
        precondition(nup.work == oldWork)
        try Data([0x4e, 0x55, 0x50, 1, 0]).write(to: package)
        precondition(nup.work != oldWork)
        nup.sourceFolder = root.appendingPathComponent("loose")
        precondition(nup.work == nup.sourceFolder)
        precondition(GamePaths(data: data, sourcePackage: package).work == splatoon.work)
        print("PASS macOS paths: installation recovery, folder selection, save layouts and title isolation")
    }
}
