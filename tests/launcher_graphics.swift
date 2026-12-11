// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import Foundation
// UI key-label formatting is outside this settings-file test.
enum KeyNames { static func shown(_ value: String) -> String { value } }
@main
struct GraphicsPresetTest {
    @MainActor static func main() throws {
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: folder) }
        let url = folder.appendingPathComponent("game.ini")
        let settings = GameSettings(url: url)
        settings.setRaw("linksol_user", "fixture-user", section: "Network")
        settings.setRaw("key_a", "K", section: "Keyboard and mouse")
        func value(_ key: String) -> String { settings.file.value(key) ?? "" }
        settings.setRaw("renderer", "1", section: "Graphics")
        let metalCache = SettingsCatalog.all.first { $0.key == "metal_cache_mb" }!
        precondition(settings.value(metalCache) == "512" && metalCache.nextLaunch)
        settings.set(metalCache, "768")
        settings.applyGraphicsPreset("Performance")
        precondition(settings.error == nil && value("resolution") == "0.75")
        precondition(value("dynamic_resolution") == "1" && value("shadows") == "0")
        precondition(value("texture_lod_bias") == "1" && value("anisotropy") == "1")
        precondition(value("fps_limit") == "game" && value("smooth_motion") == "0")
        settings.applyGraphicsPreset("Balanced")
        precondition(value("resolution") == "1" && value("dynamic_resolution_min") == "0.625")
        precondition(value("shadows") == "1" && value("depth_of_field") == "0")
        settings.applyGraphicsPreset("Quality")
        precondition(value("resolution") == "1.5" && value("dynamic_resolution") == "0")
        precondition(value("anisotropy") == "16" && value("depth_of_field") == "1")
        // Raiders' presets leave out the options that act only through Splatoon 3's hooks
        let raiders = GameSettings(url: folder.appendingPathComponent("raiders.ini"), isRaiders: true)
        let memory = SettingsCatalog.all.first { $0.key == "memory_fit_mode" }!
        let workers = SettingsCatalog.all.first { $0.key == "pipeline_threads" }!
        precondition(raiders.value(memory) == "0" && memory.nextLaunch && workers.nextLaunch)
        raiders.set(memory, "1")
        raiders.set(workers, "2")
        raiders.applyGraphicsPreset("Performance")
        let restored = GameSettings(url: raiders.url, isRaiders: true)
        precondition(restored.value(memory) == "1" && restored.value(workers) == "2")
        precondition(raiders.file.value("resolution") == "0.75" && raiders.file.value("shadows") == "0")
        precondition(raiders.file.value("bloom") == nil && raiders.file.value("dynamic_resolution") == nil)
        precondition(!raiders.appliesToGame("fog") && raiders.appliesToGame("vsync") && settings.appliesToGame("fog"))
        let before = try Data(contentsOf: url)
        settings.applyGraphicsPreset("unknown")
        let after = try Data(contentsOf: url)
        precondition(after == before)
        let reopened = GameSettings(url: url)
        precondition(reopened.file.value("resolution") == "1.5" && reopened.file.value("renderer") == "1")
        precondition(SettingsCatalog.all.first { $0.key == "renderer" }?.nextLaunch == true)
        // the Renderer picker writes renderer and vulkan_driver together, and reads them back as one choice
        let renderer = SettingsCatalog.all.first { $0.key == "renderer" }!
        precondition(reopened.value(renderer) == GameSettings.metal)
        reopened.set(renderer, GameSettings.vulkanKosmicKrisp)
        precondition(reopened.file.value("renderer") == "0" && reopened.file.value("vulkan_driver") == "kosmickrisp")
        precondition(GameSettings(url: url).value(renderer) == GameSettings.vulkanKosmicKrisp)
        reopened.set(renderer, GameSettings.metal)
        precondition(reopened.file.value("renderer") == "1" && reopened.file.value("vulkan_driver") == "kosmickrisp")
        reopened.set(renderer, GameSettings.vulkanAuto)
        precondition(reopened.file.value("renderer") == "0" && reopened.file.value("vulkan_driver") == "auto")
        precondition(reopened.value(metalCache) == "768")
        precondition(reopened.file.value("linksol_user") == "fixture-user" && reopened.file.value("key_a") == "K")
        reopened.setControllerMapping("south", "A")
        reopened.setControllerMapping("lt", "ZR")
        reopened.setControllerMapping("south", "B")
        precondition(reopened.controllerValue("south") == "B" && reopened.controllerValue("lt") == "ZR")
        precondition(GameSettings(url: url).controllerValue("lt") == "ZR")
        for key in ["bloom", "shadows", "depth_of_field"] {
            precondition(SettingsCatalog.all.first { $0.key == key }?.nextLaunch == true)
        }
        let smooth = SettingsCatalog.all.first { $0.key == "smooth_motion" }!
        let fps = SettingsCatalog.all.first { $0.key == "fps_limit" }!
        precondition(!settings.smoothMotionEnabled)
        settings.set(smooth, "1")
        settings.set(fps, "100")
        precondition(settings.smoothMotionEnabled && value("fps_limit") == "100")
        settings.set(smooth, "0")
        precondition(!settings.smoothMotionEnabled && value("fps_limit") == "game")
        print("PASS Swift graphics presets: persistence, unrelated settings, restart flags")
    }
}
