// SPDX-License-Identifier: GPL-3.0-or-later
// Pure VDF tests include the implementation to inspect preserved fields without touching Steam.
#include "../src/launcher/Shortcuts/shortcuts.cpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
#include <chrono>

int main() {
    const std::string title = "0100C2500FC20000";
    const std::string exe = "/Applications/Inky paint 'β'/inkypaint";
    const std::string data = "/Games/100% $HOME `test`/it's here";
    auto merged = mergeSteam({}, exe, "Splatoon 3", title, data, "/art/portrait.png");
    Reader r{merged.contents}; auto root = r.node();
    assert(root.children.size() == 1 && r.at + 1 == merged.contents.size());
    auto& game = root.children[0];
    assert(field(game, "LaunchOptions")->value == options(title, data));
    assert(field(game, "Exe")->value == quoted(exe));
    assert(field(game, "appid")->value == number(merged.appid));
    assert(merged.appid & 0x80000000u);
    // An existing user's unrelated shortcut, unknown fields and custom tags survive byte for byte.
    Node unrelated{0, "7", {}, {}, {Node{1, "appname", "Another game", {}, {}}, Node{7, "future", "12345678", {}, {}}}};
    root.children.insert(root.children.begin(), unrelated);
    auto& owned = root.children.back();
    set(owned, "appid", 2, number(0x87654321u));
    set(owned, "lastplayed", 2, number(456));
    set(owned, "allowoverlay", 2, number(0));
    field(owned, "tags")->children.push_back(Node{1, "1", "My favourites", {}, {}});
    field(owned, "tags")->raw.clear();
    owned.raw.clear(); root.raw.clear();
    auto before = encode(root) + '\10';
    auto updated = mergeSteam(before, exe, "Renamed game", title, data, "/new/art.png");
    Reader after{updated.contents}; auto changed = after.node();
    assert(changed.children.size() == 2);
    assert(encode(changed.children.front()) == encode(unrelated));
    auto& existing = changed.children.back();
    assert(updated.appid == 0x87654321u);
    assert(field(existing, "lastplayed")->value == number(456));
    assert(field(existing, "AllowOverlay")->value == number(0));
    assert(field(existing, "tags")->children.back().value == "My favourites");
    assert(field(existing, "AppName")->value == "Renamed game");
    assert(field(existing, "icon")->value == "/new/art.png");
    // A different title or data installation gets a separate entry.
    auto second = mergeSteam(updated.contents, exe, "Raiders", "0400380020056000", data, "");
    Reader two{second.contents}; assert(two.node().children.size() == 3);
    for (const auto& invalid : {Bytes("\0shortcuts\0\0", 12), Bytes("\0wrong\0\10\10", 9), merged.contents.substr(0, merged.contents.size() - 1), merged.contents + "x"}) {
        bool threw = false;
        try { mergeSteam(invalid, exe, "Game", title, data, ""); } catch (const std::exception&) { threw = true; }
        assert(threw);
    }
    // Truncation at every byte must fail safely.
    for (size_t i = 1; i < merged.contents.size(); ++i) {
        bool threw = false;
        try { mergeSteam(merged.contents.substr(0, i), exe, "Game", title, data, ""); } catch (...) { threw = true; }
        assert(threw);
    }
    assert(quoted("C:\\Game\\") == "\"C:\\Game\\\\\"");
    assert(quoted("a\"b") == "\"a\\\"b\"");
#ifndef _WIN32
    auto temp = fs::temp_directory_path() / ("inky-shortcuts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(temp / "100% ' $HOME `test` β");
    auto fake = temp / "launcher ' β";
    auto output = temp / "arguments";
    write(fake, "#!/bin/sh\nprintf '%s\\n' \"$@\" > " + shell(output.u8string()) + "\n");
    fs::permissions(fake, fs::perms::owner_all);
    auto folder = temp / "100% ' $HOME `test` β";
#ifdef __APPLE__
    auto shortcut = temp / "Game.app";
#else
    auto shortcut = temp / "Game.desktop";
#endif
    char error[2048]{};
    assert(inky_desktop_shortcut(fake.c_str(), "Game & More", title.c_str(), folder.c_str(), "", shortcut.c_str(), error, sizeof error) == 0);
    assert(inky_desktop_shortcut(fake.c_str(), "Game", title.c_str(), folder.c_str(), "", shortcut.c_str(), error, sizeof error) != 0);
#ifdef __APPLE__
    assert(std::system(shell((shortcut / "Contents/MacOS/play").u8string()).c_str()) == 0);
    assert(read(output) == "--launch-game\n" + title + "\n--data-dir\n" + folder.u8string() + "\n");
    assert(read(shortcut / "Contents/Info.plist").find("Game &amp; More") != std::string::npos);
#else
    assert(read(shortcut).find("100%%") != std::string::npos);
#endif
    fs::remove_all(temp);
#endif
    std::cout << "Shortcut serialization, preservation, quoting and desktop export passed\n";
}
