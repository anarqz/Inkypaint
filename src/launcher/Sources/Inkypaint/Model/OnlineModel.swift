// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import Foundation
import Observation

/// Online play on LinkSol: the account (its user name in the launcher's defaults, its password in an owner-only local file), its
/// friends and requests, and the game's settings that turn it on ([Network] in the game's .ini: network, linksol,
/// linksol_server, linksol_user). The game signs in itself, with the password the launcher hands it at start.
@Observable
@MainActor
final class OnlineModel {
    enum Account: Equatable {
        case signedOut
        case signingIn
        case signedIn
    }

    private(set) var account: Account = .signedOut
    private(set) var me: LinkSolPlayer?
    private(set) var friends: [LinkSolPlayer] = []
    private(set) var incoming: [LinkSolFriendRequest] = []
    private(set) var outgoing: [LinkSolFriendRequest] = []
    private(set) var error: String?
    private(set) var notice: String?
    private(set) var refreshed: Date?
    private(set) var busy: Set<String> = [] // the requests and friends an action is under way for
    let patches = LinkSolPatches()

    private(set) var username: String
    private(set) var server: String
    private var session: LinkSolSession?
    /// The game's settings, the app model's (it changes with the data folder)
    var settings: GameSettings?

    init() {
        username = UserDefaults.standard.string(forKey: "linksolUser") ?? ""
        server = UserDefaults.standard.string(forKey: "linksolServer") ?? LinkSol.defaultServer
        if !username.isEmpty, let password = LinkSolCredentials.load(account: username) {
            session = LinkSolSession(server: server, username: username, password: password)
            account = .signedIn
        }
    }

    var isSignedIn: Bool { account == .signedIn }

    // MARK: the game's settings

    private static let network = "Network"
    /// Online play: on in the game's settings, with an account to play as
    var playsOnline: Bool { isSignedIn && settings?.file.value("linksol") == "1" }

    func setPlaysOnline(_ on: Bool) {
        guard let s = settings else { return }
        s.setRaw("linksol", on ? "1" : "0", section: Self.network)
        if on {
            s.setRaw("network", "1", section: Self.network) // LinkSol needs the game online
            s.setRaw("linksol_user", username, section: Self.network)
            s.setRaw("linksol_server", server, section: Self.network)
        }
    }

    /// The password the game signs in with, when it plays online
    func passwordForGame() -> String? {
        guard playsOnline else { return nil }
        return LinkSolCredentials.load(account: username)
    }

    // MARK: the account

    func signIn(username: String, password: String, server: String) async {
        let username = username.trimmingCharacters(in: .whitespaces)
        let server = server.trimmingCharacters(in: .whitespaces).isEmpty ? LinkSol.defaultServer
            : server.trimmingCharacters(in: .whitespaces)
        guard !username.isEmpty, !password.isEmpty else {
            error = L("Enter your LinkSol user name and password.")
            return
        }
        account = .signingIn
        error = nil
        let candidate = LinkSolSession(server: server, username: username, password: password)
        do {
            try await candidate.signIn()
            let me = try await candidate.me()
            try LinkSolCredentials.save(password, account: username)
            if self.username != username, !self.username.isEmpty { LinkSolCredentials.delete(account: self.username) }
            self.username = username
            self.server = server
            UserDefaults.standard.set(username, forKey: "linksolUser")
            UserDefaults.standard.set(server, forKey: "linksolServer")
            session = candidate
            self.me = me
            account = .signedIn
            setPlaysOnline(true)
            await refresh()
        } catch {
            account = session == nil ? .signedOut : .signedIn
            self.error = error.localizedDescription
        }
    }

    func signOut() {
        setPlaysOnline(false)
        LinkSolCredentials.delete(account: username)
        session = nil
        me = nil
        friends = []
        incoming = []
        outgoing = []
        refreshed = nil
        error = nil
        account = .signedOut
    }

    // MARK: friends

    /// The account, its friends and its requests, fetched together
    func refresh() async {
        guard let session else { return }
        do {
            async let who = session.me()
            async let list = session.friends()
            async let requests = session.requests()
            let (m, f, r) = try await (who, list, requests)
            me = m
            friends = f.sorted { a, b in
                if a.isOnline != b.isOnline { return a.isOnline }
                if a.favorite != b.favorite { return a.favorite }
                return a.nickname.localizedCaseInsensitiveCompare(b.nickname) == .orderedAscending
            }
            incoming = r.incoming
            outgoing = r.outgoing
            refreshed = Date()
            error = nil
        } catch {
            self.error = error.localizedDescription
        }
    }

    /// A request to the friend code given (SW-1234-5678-9012, or its twelve digits)
    func sendRequest(_ code: String) async -> Bool {
        let digits = code.filter(\.isNumber)
        guard digits.count == 12 else {
            error = L("A friend code has twelve digits: SW-1234-5678-9012.")
            return false
        }
        let formatted = "SW-" + [0, 4, 8].map { i in
            String(digits[digits.index(digits.startIndex, offsetBy: i)..<digits.index(digits.startIndex, offsetBy: i + 4)])
        }.joined(separator: "-")
        return await act(formatted, done: L("Friend request sent to %1.", formatted)) {
            try await $0.sendRequest(friendCode: formatted)
        }
    }

    func accept(_ r: LinkSolFriendRequest) async {
        _ = await act(r.id, done: L("You and %1 are friends now.", r.other.nickname)) { try await $0.settle(r.id, "accept") }
    }
    func decline(_ r: LinkSolFriendRequest) async {
        _ = await act(r.id, done: nil) { try await $0.settle(r.id, "deny") }
    }
    func cancel(_ r: LinkSolFriendRequest) async {
        _ = await act(r.id, done: nil) { try await $0.settle(r.id, "cancel") }
    }
    func remove(_ f: LinkSolPlayer) async {
        _ = await act(f.id, done: L("%1 was removed from your friends.", f.nickname)) { try await $0.remove(friend: f.id) }
    }

    func uploadSupportLogs(game: String, logs: [String: String]) async -> String {
        guard let session else { return L("Sign in to LinkSol to send logs.") }
        guard !logs.isEmpty else { return L("No game logs were found.") }
        do {
            let response = try await session.call("POST", "/emulator/v1/support-logs", json: ["game": game, "logs": logs])
            guard response.ok else { return response.message }
            return L("Logs sent to LinkSol support.") + " " + (response.json?["report"] as? String ?? "")
        } catch {
            return error.localizedDescription
        }
    }

    func dismissNotice() { notice = nil }

    private func act(_ key: String, done: String?, _ body: (LinkSolSession) async throws -> Void) async -> Bool {
        guard let session, !busy.contains(key) else { return false }
        busy.insert(key)
        defer { busy.remove(key) }
        do {
            try await body(session)
            error = nil
            notice = done
            await refresh()
            return true
        } catch {
            self.error = error.localizedDescription
            return false
        }
    }
}
