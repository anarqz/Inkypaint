// SPDX-License-Identifier: GPL-3.0-or-later
#include "shortcuts.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#else
#include <signal.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#endif

namespace {
namespace fs = std::filesystem;
using Bytes = std::string;
fs::path path(const char* s) { return fs::u8path(s); }
std::string read(const fs::path& p) {
    if (!fs::exists(p)) return {};
    if (fs::file_size(p) > 32 * 1024 * 1024) throw std::runtime_error("Steam shortcuts file is too large.");
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("Could not read " + p.u8string());
    return {std::istreambuf_iterator<char>(f), {}};
}
void write(const fs::path& p, const Bytes& bytes) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f || !f.write(bytes.data(), bytes.size()) || !f.flush())
        throw std::runtime_error("Could not write " + p.u8string());
}
std::string shell(const std::string& s) {
    std::string out = "'";
    for (char c : s) out += c == '\'' ? "'\\''" : std::string(1, c);
    return out + "'";
}
std::string quoted(const std::string& s) {
    // CommandLineToArgvW-compatible quoting; also accepted by Steam on Unix.
    std::string out = "\"";
    size_t slashes = 0;
    for (char c : s) {
        if (c == '\\') { ++slashes; continue; }
        out.append(slashes * (c == '"' ? 2 : 1), '\\');
        slashes = 0;
        if (c == '"') out += '\\';
        out += c;
    }
    out.append(slashes * 2, '\\');
    return out + '"';
}
std::string options(const std::string& title, const std::string& data) {
    return "--launch-game " + quoted(title) + " --data-dir " + quoted(data);
}
void validate(const std::string& exe, const std::string& title, const std::string& data) {
    if (title != "0100C2500FC20000" && title != "0400380020056000")
        throw std::runtime_error("Unknown game title.");
    if (!fs::is_regular_file(fs::u8path(exe)) || !fs::is_directory(fs::u8path(data)))
        throw std::runtime_error("The launcher or game data folder is missing.");
    if (exe.find_first_of("\r\n") != exe.npos || data.find_first_of("\r\n") != data.npos)
        throw std::runtime_error("Shortcut paths cannot contain line breaks.");
}
std::string xml(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) { case '&': out += "&amp;"; break; case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break; case '"': out += "&quot;"; break; default: out += c; }
    }
    return out;
}
// Keep each field's original bytes, including fields Steam adds in future versions.
struct Node { unsigned type; std::string key, value; Bytes raw; std::vector<Node> children; };
struct Reader {
    const Bytes& bytes; size_t at = 0;
    void need(size_t n) { if (n > bytes.size() - at) throw std::runtime_error("Steam shortcuts file is truncated; it was left unchanged."); }
    unsigned byte() { need(1); return (unsigned char)bytes[at++]; }
    std::string z() {
        auto end = bytes.find('\0', at);
        if (end == bytes.npos) throw std::runtime_error("Invalid Steam shortcuts string.");
        auto s = bytes.substr(at, end - at); at = end + 1; return s;
    }
    Node node(unsigned depth = 0) {
        if (depth > 32) throw std::runtime_error("Steam shortcuts are nested too deeply.");
        size_t start = at;
        Node n{}; n.type = byte(); n.key = z();
        if (n.type == 0) {
            while (true) { need(1); if ((unsigned char)bytes[at] == 8) { ++at; break; } n.children.push_back(node(depth + 1)); }
        } else if (n.type == 1) n.value = z();
        else if (n.type == 2 || n.type == 3 || n.type == 4 || n.type == 6) { need(4); n.value = bytes.substr(at, 4); at += 4; }
        else if (n.type == 7 || n.type == 10) { need(8); n.value = bytes.substr(at, 8); at += 8; }
        else if (n.type == 5) {
            need(2); size_t count = (unsigned char)bytes[at] | ((unsigned char)bytes[at + 1] << 8);
            need(2 + count * 2); n.value = bytes.substr(at, 2 + count * 2); at += 2 + count * 2;
        } else throw std::runtime_error("Unsupported Steam shortcuts field; the file was left unchanged.");
        n.raw = bytes.substr(start, at - start); return n;
    }
};
Bytes encode(const Node& n) {
    if (!n.raw.empty()) return n.raw;
    Bytes b(1, char(n.type)); b += n.key; b += '\0';
    if (n.type == 0) { for (const auto& c : n.children) b += encode(c); b += '\10'; }
    else { b += n.value; if (n.type == 1) b += '\0'; }
    return b;
}
Node* field(Node& n, const std::string& key) {
    auto lower = [](std::string text) { for (auto& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A'; return text; };
    for (auto& c : n.children) if (lower(c.key) == lower(key)) return &c;
    return nullptr;
}
void set(Node& n, const std::string& key, unsigned type, const std::string& value) {
    Node v{type, key, value, {}, {}};
    if (auto* old = field(n, key)) *old = v; else n.children.push_back(v);
    n.raw.clear();
}
Bytes number(uint32_t v) { Bytes b; for (int i = 0; i < 4; ++i) b += char(v >> (8 * i)); return b; }
uint32_t crc(const std::string& text) {
    uint32_t c = ~0u;
    for (unsigned char b : text) { c ^= b; for (int j = 0; j < 8; ++j) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u))); }
    return ~c;
}
struct SteamShortcut { Bytes contents; uint32_t appid; };
SteamShortcut mergeSteam(const Bytes& original, const std::string& executable, const std::string& name,
                         const std::string& title, const std::string& data, const std::string& icon) {
    Node root{0, "shortcuts", {}, {}, {}};
    if (!original.empty()) {
        Reader r{original}; root = r.node();
        if (root.type != 0 || root.key != "shortcuts" || r.at + 1 != original.size() || (unsigned char)original[r.at] != 8)
            throw std::runtime_error("Invalid Steam shortcuts file; it was left unchanged.");
    }
    std::string exe = quoted(executable), args = options(title, data);
    uint32_t appid = crc(exe + name + args) | 0x80000000u;
    Node* target = nullptr;
    unsigned next = 0;
    for (auto& child : root.children) {
        if (child.type != 0) throw std::runtime_error("Invalid Steam shortcut entry.");
        try { next = std::max(next, unsigned(std::stoul(child.key) + 1)); } catch (...) { throw std::runtime_error("Invalid Steam shortcut index."); }
        auto* oldExe = field(child, "exe"); if (!oldExe) oldExe = field(child, "Exe");
        auto* oldArgs = field(child, "LaunchOptions");
        if (oldExe && oldExe->value == exe && oldArgs && oldArgs->value == args) target = &child;
    }
    if (!target) { root.children.push_back(Node{0, std::to_string(next), {}, {}, {}}); target = &root.children.back(); }
    else if (auto* old = field(*target, "appid"); old && old->type == 2 && old->value.size() == 4) {
        appid = 0; for (int i = 0; i < 4; ++i) appid |= uint32_t((unsigned char)old->value[i]) << (8 * i);
    }
    set(*target, "appid", 2, number(appid)); set(*target, "AppName", 1, name);
    set(*target, "Exe", 1, exe); set(*target, "StartDir", 1, quoted(fs::u8path(executable).parent_path().u8string()));
    set(*target, "icon", 1, icon); set(*target, "LaunchOptions", 1, args);
    if (!field(*target, "IsHidden")) set(*target, "IsHidden", 2, number(0));
    if (!field(*target, "AllowDesktopConfig")) set(*target, "AllowDesktopConfig", 2, number(1));
    if (!field(*target, "AllowOverlay")) set(*target, "AllowOverlay", 2, number(1));
    if (!field(*target, "OpenVR")) set(*target, "OpenVR", 2, number(0));
    if (!field(*target, "tags")) {
        target->children.push_back(Node{0, "tags", {}, {}, {Node{1, "0", "Inkypaint", {}, {}}}});
    }
    root.raw.clear();
    return {encode(root) + '\10', appid};
}
template <class F> int attempt(char* error, size_t capacity, F f) {
    try { f(); if (capacity) error[0] = 0; return 0; }
    catch (const std::exception& e) { if (capacity) std::snprintf(error, capacity, "%s", e.what()); return 1; }
}
}

int inky_steam_running(void) {
#ifdef _WIN32
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 1;
    PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
    bool running = false;
    if (Process32FirstW(snap, &entry)) do {
        if (_wcsicmp(entry.szExeFile, L"steam.exe") == 0) { running = true; break; }
    } while (Process32NextW(snap, &entry));
    CloseHandle(snap); return running;
#elif defined(__APPLE__)
    int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0}; size_t size = 0;
    if (sysctl(mib, 4, nullptr, &size, nullptr, 0) != 0) return 1;
    std::vector<kinfo_proc> procs(size / sizeof(kinfo_proc) + 64); size = procs.size() * sizeof(kinfo_proc);
    if (sysctl(mib, 4, procs.data(), &size, nullptr, 0) != 0) return 1;
    for (size_t i = 0; i < size / sizeof(kinfo_proc); ++i)
        if (std::strcmp(procs[i].kp_proc.p_comm, "steam_osx") == 0 || std::strcmp(procs[i].kp_proc.p_comm, "steam") == 0) return 1;
    return 0;
#else
    std::error_code ec;
    for (const auto& p : fs::directory_iterator("/proc", ec)) {
        std::ifstream f(p.path() / "comm"); std::string name; std::getline(f, name);
        if (name == "steam" || name == "steam.exe") return 1;
    }
    return ec ? 1 : 0;
#endif
}

int inky_desktop_shortcut(const char* executable, const char* name, const char* title,
                          const char* data, const char* icon, const char* destination,
                          char* error, size_t capacity) {
    return attempt(error, capacity, [&] {
        (void)icon;
        validate(executable, title, data);
        const auto dest = path(destination);
        if (fs::exists(dest)) throw std::runtime_error("A shortcut with this name already exists. Choose another name or remove it first.");
#ifdef _WIN32
        HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IShellLinkW* link = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&link);
        if (SUCCEEDED(hr)) {
            auto args = fs::u8path(options(title, data)).wstring();
            link->SetPath(path(executable).c_str()); link->SetArguments(args.c_str());
            link->SetWorkingDirectory(path(executable).parent_path().c_str());
            link->SetIconLocation(path(executable).c_str(), 0);
            IPersistFile* persist = nullptr;
            hr = link->QueryInterface(IID_IPersistFile, (void**)&persist);
            if (SUCCEEDED(hr)) { hr = persist->Save(dest.c_str(), TRUE); persist->Release(); }
            link->Release();
        }
        if (SUCCEEDED(initialized)) CoUninitialize();
        if (FAILED(hr)) throw std::runtime_error("Windows could not create the shortcut.");
#elif defined(__APPLE__)
        fs::create_directories(dest / "Contents/MacOS");
        write(dest / "Contents/MacOS/play", "#!/bin/sh\nexec " + shell(executable) + " --launch-game " + shell(title) + " --data-dir " + shell(data) + "\n");
        fs::permissions(dest / "Contents/MacOS/play", fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec);
        write(dest / "Contents/Info.plist", "<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>play</string><key>CFBundleName</key><string>" + xml(name) + "</string><key>CFBundleIdentifier</key><string>net.linksol.inkypaint.shortcut." + title + "</string><key>CFBundlePackageType</key><string>APPL</string><key>LSUIElement</key><true/></dict></plist>");
#else
        auto desktopQuote = [](const std::string& s) {
            std::string out = "\"";
            for (char c : s) { if (c == '%') out += '%'; if (c == '"' || c == '\\' || c == '$' || c == '`') out += '\\'; out += c; }
            return out + '"';
        };
        auto entry = [](const std::string& s) {
            std::string out;
            for (char c : s) { if (c == '\\') out += '\\'; if (c == '\n' || c == '\r') out += ' '; else out += c; }
            return out;
        };
        write(dest, "[Desktop Entry]\nType=Application\nName=" + entry(name) + "\nExec=" + entry(desktopQuote(executable) + " --launch-game " + desktopQuote(title) + " --data-dir " + desktopQuote(data)) + "\nIcon=" + entry(icon) + "\nTerminal=false\nCategories=Game;\n");
        fs::permissions(dest, fs::perms::owner_all | fs::perms::group_read | fs::perms::others_read);
#endif
    });
}

int inky_steam_shortcut(const char* executable, const char* name, const char* title,
                        const char* data, const char* icon, const char* account,
                        const char* artwork, char* error, size_t capacity) {
    return attempt(error, capacity, [&] {
        validate(executable, title, data);
        if (inky_steam_running()) throw std::runtime_error("Exit Steam completely, then add the game again. Steam rewrites shortcuts while it is running.");
        auto user = path(account);
        auto idText = user.filename().u8string();
        if (idText.empty() || idText.find_first_not_of("0123456789") != idText.npos || user.parent_path().filename() != "userdata" || !fs::is_directory(user))
            throw std::runtime_error("Choose your Steam/userdata/<account number> folder.");
        auto config = user / "config"; fs::create_directories(config);
        auto file = config / "shortcuts.vdf";
        Bytes original = read(file);
        auto merged = mergeSteam(original, executable, name, title, data, icon);
        auto appid = merged.appid;
        auto grid = config / "grid"; fs::create_directories(grid);
        const char* sources[] = {"portrait.png", "landscape.png", "hero.png", "logo.png"};
        const char* suffixes[] = {"p.png", ".png", "_hero.png", "_logo.png"};
        for (int i = 0; i < 4; ++i) {
            auto source = path(artwork) / sources[i];
            if (*artwork && fs::is_regular_file(source)) fs::copy_file(source, grid / (std::to_string(appid) + suffixes[i]), fs::copy_options::overwrite_existing);
        }
        if (fs::exists(file)) fs::copy_file(file, config / "shortcuts.vdf.inkypaint.bak", fs::copy_options::overwrite_existing);
        auto tmp = config / "shortcuts.vdf.inkypaint.tmp";
        write(tmp, merged.contents);
        if (inky_steam_running()) { fs::remove(tmp); throw std::runtime_error("Steam started during export. Exit it and try again."); }
#ifdef _WIN32
        if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) throw std::runtime_error("Could not replace Steam shortcuts.");
#else
        fs::rename(tmp, file);
#endif
    });
}
