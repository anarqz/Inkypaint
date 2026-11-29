// SPDX-License-Identifier: GPL-3.0-or-later
import AppKit
import Foundation
import Observation
import LauncherShortcuts

@Observable @MainActor
final class ShortcutsModel {
    var status = ""
    var busy = false
    struct Account: Identifiable {
        var path: String
        var id: String { path }
        var label: String { L("Steam account %1", URL(fileURLWithPath: path).lastPathComponent) }
    }
    var accounts: [Account] {
        let users = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/Steam/userdata")
        return ((try? FileManager.default.contentsOfDirectory(at: users, includingPropertiesForKeys: [.isDirectoryKey])) ?? [])
            .filter { UInt64($0.lastPathComponent) != nil && $0.lastPathComponent != "0" && (try? $0.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true }
            .map { Account(path: $0.path) }.sorted { $0.path < $1.path }
    }
    private var executable: String { Bundle.main.executableURL?.path ?? URL(fileURLWithPath: CommandLine.arguments[0]).path }
    private func folder(_ paths: GamePaths) throws -> URL {
        let url = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("inkypaint/artwork/\(paths.titleID)")
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }
    private func savePNG(_ image: NSImage, to url: URL) throws {
        guard let tiff = image.tiffRepresentation, let rep = NSBitmapImageRep(data: tiff),
              let png = rep.representation(using: .png, properties: [:]) else {
            throw NSError(domain: "Inkypaint", code: 1, userInfo: [NSLocalizedDescriptionKey: L("Could not create artwork.")])
        }
        try png.write(to: url, options: .atomic)
    }
    private func artwork(_ paths: GamePaths) throws -> URL {
        let dir = try folder(paths)
        let source = NSImage(contentsOf: dir.appendingPathComponent("source.png")) ?? (paths.isRaiders ? nil : Branding.logo)
        let names = ["portrait.png", "landscape.png", "hero.png", "logo.png"]
        let sizes = [NSSize(width: 600, height: 900), NSSize(width: 920, height: 430), NSSize(width: 1920, height: 620), NSSize(width: 640, height: 360)]
        for (index, name) in names.enumerated() {
            let size = sizes[index]
            let image = NSImage(size: size, flipped: false) { rect in
                (index == 3 ? NSColor.clear : NSColor(red: 0.12, green: 0.08, blue: 0.22, alpha: 1)).setFill()
                rect.fill()
                let area = rect.insetBy(dx: 30, dy: 30)
                if let source, source.size.width > 0, source.size.height > 0 {
                    let scale = min(area.width / source.size.width, area.height / source.size.height)
                    let s = NSSize(width: source.size.width * scale, height: source.size.height * scale)
                    source.draw(in: NSRect(x: (size.width - s.width) / 2, y: (size.height - s.height) / 2, width: s.width, height: s.height))
                } else {
                    let attrs: [NSAttributedString.Key: Any] = [.font: NSFont.boldSystemFont(ofSize: 54), .foregroundColor: NSColor.white]
                    let text = paths.name as NSString
                    let bounds = text.boundingRect(with: area.size, options: [.usesLineFragmentOrigin], attributes: attrs)
                    text.draw(in: NSRect(x: area.minX, y: (size.height - bounds.height) / 2, width: area.width, height: bounds.height), withAttributes: attrs)
                }
                return true
            }
            try savePNG(image, to: dir.appendingPathComponent(name))
        }
        return dir
    }
    func desktop(_ paths: GamePaths) {
        guard !busy else { return }
        do {
            let art = try artwork(paths)
            let desktop = FileManager.default.urls(for: .desktopDirectory, in: .userDomainMask)[0]
            let destination = desktop.appendingPathComponent("\(paths.name) (Inkypaint).app")
            var error = [CChar](repeating: 0, count: 2048)
            let result = inky_desktop_shortcut(executable, paths.name, paths.titleID, paths.data.path,
                art.appendingPathComponent("portrait.png").path, destination.path, &error, error.count)
            status = result == 0 ? L("Created %1 on your desktop.", destination.lastPathComponent) : String(cString: error)
            if result == 0, let icon = NSImage(contentsOf: art.appendingPathComponent("portrait.png")) {
                NSWorkspace.shared.setIcon(icon, forFile: destination.path, options: [])
            }
        } catch { status = error.localizedDescription }
    }
    func chooseArtwork(_ paths: GamePaths) {
        guard !busy else { return }
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.png, .jpeg, .webP]
        panel.canChooseDirectories = false
        guard panel.runModal() == .OK, let url = panel.url, let image = NSImage(contentsOf: url) else { return }
        do {
            try savePNG(image, to: folder(paths).appendingPathComponent("source.png"))
            status = L("Artwork selected. Add to Steam to apply it.")
        } catch { status = error.localizedDescription }
    }
    func chooseAccount() -> String? {
        let panel = NSOpenPanel()
        panel.title = L("Choose Steam/userdata/<account number>")
        panel.canChooseFiles = false; panel.canChooseDirectories = true
        return panel.runModal() == .OK ? panel.url?.path : nil
    }
    func steam(_ paths: GamePaths, account: String) async {
        guard !busy else { return }
        guard !account.isEmpty else { status = L("Select a Steam account first."); return }
        guard inky_steam_running() == 0 else { status = L("Exit Steam completely, then add the game again."); return }
        busy = true
        status = L("Finding game artwork…")
        defer { busy = false }
        do {
            let dir = try folder(paths)
            let source = dir.appendingPathComponent("source.png")
            if !FileManager.default.fileExists(atPath: source.path) {
                // The public page-images endpoint needs no SteamGridDB API key.
                let title = paths.isRaiders ? "Splatoon_Raiders" : "Splatoon_3"
                let url = URL(string: "https://en.wikipedia.org/w/api.php?action=query&format=json&prop=pageimages&piprop=thumbnail&pithumbsize=1000&titles=\(title)")!
                var request = URLRequest(url: url, timeoutInterval: 10)
                request.setValue("Inkypaint (game artwork)", forHTTPHeaderField: "User-Agent")
                if let (data, _) = try? await URLSession.shared.data(for: request),
                   let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                   let query = json["query"] as? [String: Any], let pages = query["pages"] as? [String: [String: Any]],
                   let page = pages.values.first, let thumbnail = page["thumbnail"] as? [String: Any],
                   let text = thumbnail["source"] as? String, let imageURL = URL(string: text),
                   imageURL.scheme == "https", imageURL.host?.hasSuffix(".wikimedia.org") == true,
                   let (bytes, _) = try? await URLSession.shared.data(for: URLRequest(url: imageURL, timeoutInterval: 10)),
                   bytes.count <= 16 * 1024 * 1024, let image = NSImage(data: bytes) {
                    try? savePNG(image, to: source)
                }
            }
            let art = try artwork(paths)
            var error = [CChar](repeating: 0, count: 2048)
            let result = inky_steam_shortcut(executable, paths.name, paths.titleID, paths.data.path,
                art.appendingPathComponent("portrait.png").path, account, art.path, &error, error.count)
            status = result == 0 ? L("Added to Steam with artwork. Start Steam to play.") : String(cString: error)
        } catch { status = error.localizedDescription }
    }
}
