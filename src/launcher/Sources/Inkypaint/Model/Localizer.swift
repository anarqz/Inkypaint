// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import Combine
import Foundation

/// The launcher's language: the catalog code in use and its table, English source text -> translation
/// (dist/launcher/i18n/<code>.json, tools/launcher_i18n.py). English has no catalog: a missing catalog or string shows
/// the English text. RootView observes it and redraws the whole window under .id(code) when the code changes.
final class Localizer: ObservableObject, @unchecked Sendable {
    static let shared = Localizer()

    @Published private(set) var code = "en"
    /// Read from any thread through L(), written on the main thread: the lock keeps the two apart
    private let lock = NSLock()
    private var table: [String: String] = [:]

    private init() {}

    /// Uses the catalog of code ("en" or an unknown code: the source text)
    @MainActor func use(_ code: String) {
        guard code != self.code else { return }
        let loaded = Self.load(code)
        lock.lock()
        table = loaded
        lock.unlock()
        self.code = code
    }

    func translate(_ text: String) -> String {
        lock.lock()
        defer { lock.unlock() }
        return table[text] ?? text
    }

    private static func load(_ code: String) -> [String: String] {
        guard code != "en", !code.contains("/") else { return [:] }
        for bundle in bundles {
            guard let url = bundle.url(forResource: code, withExtension: "json", subdirectory: "i18n"),
                  let data = try? Data(contentsOf: url),
                  let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { continue }
            var out: [String: String] = [:]
            for (key, value) in object {
                if let s = value as? String, !s.isEmpty { out[key] = s }
            }
            return out
        }
        return [:]
    }

    /// Where the catalogs are: the app's Resources/i18n (scripts/package-launcher.sh copies them there from
    /// dist/launcher/i18n), or for a run from Xcode or `swift run`, dist/launcher/i18n in the checkout this file is in.
    /// Theme.swift finds the splats the same way.
    private static let bundles: [Bundle] = {
        var found = [Bundle.main]
        let checkout = URL(fileURLWithPath: #filePath).deletingLastPathComponent() // Model
            .appendingPathComponent("../../../../../dist/launcher").standardizedFileURL
        if let dev = Bundle(path: checkout.path) { found.append(dev) }
        return found
    }()
}

/// The text in the launcher's language, with %1 to %9 replaced by the arguments. The text is one string literal, the
/// key that tools/launcher_i18n.py extracts: never an interpolation.
func L(_ text: String, _ args: CustomStringConvertible...) -> String {
    let translated = Localizer.shared.translate(text)
    guard !args.isEmpty else { return translated }
    // one pass, so that an argument that contains "%2" is not replaced again
    var out = ""
    var i = translated.startIndex
    while i < translated.endIndex {
        let c = translated[i]
        let next = translated.index(after: i)
        if c == "%", next < translated.endIndex, let n = translated[next].wholeNumberValue, n >= 1, n <= 9,
           n <= args.count {
            out += args[n - 1].description
            i = translated.index(after: next)
        } else {
            out.append(c)
            i = next
        }
    }
    return out
}

/// Marks text for tools/launcher_i18n.py that a view shows later through L(value). It returns the text as is.
func LN(_ text: String) -> String { text }
