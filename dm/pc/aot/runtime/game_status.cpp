// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_status.h"

#include "guest_arena.h"
#include "kbm_input.h"
#include "sdl3_gamepad.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <system_error>
#include <thread>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace pc_aot {
namespace {

std::filesystem::path launcher_file(const char *suffix) {
    const char *work = std::getenv("DM_WORK_DIR");
    const char *title = std::getenv("DM_TITLE_ID");
    if (!work || !*work || !title || !*title) return {};
    return std::filesystem::path(work) / (std::string(title) + suffix);
}

long own_pid() {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(getpid());
#endif
}

// Writes the file through a temporary beside it and a rename, so the launcher never reads half.
bool replace_file(const std::filesystem::path &path, const std::string &text) {
    auto staged = path;
    staged += ".tmp";
    {
        std::ofstream out(staged, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out.flush()) {
            out.close();
            std::error_code ec;
            std::filesystem::remove(staged, ec);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(staged, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(staged, path, ec);
    }
    if (ec) std::filesystem::remove(staged, ec);
    return !ec;
}

// Splatoon 3 12.0.1 (main build 90550D9101B015325E1A1C2D4195ADB462422D52). Each address is a GOT
// slot in main, as an offset from main's base, that holds a pointer to the variable; the slot's
// relocated value (base + its target) is checked before any read, so the reads only run on the
// image they were found in. Found by ScarletNX (inkypaint_teamlight.c, inkypaint_presence.c, at
// main = 0x8007000); rechecked on the 12.0.1 ExeFS by disassembly where noted.
//
// Team colour (inkypaint_teamlight.c):
// - the team colour manager at [[0x5f30490]]: four sets of 0x12c bytes from +0x2b8, each with its
//   colour as RGBA floats at +0x110. The provider at main+0x1345e80 loads that slot
//   (ldr x9, [x9, #0x490] at +0x1345eb0), adds 0x2b8 and indexes by team * 0x12c; the setter at
//   main+0x13cb790 stores the colour at +0x110.
// - the local player at [[[0x5f2c560] + 0x108] + 8], its team the s32 at +0x6b8 (0 Alpha, 1 Bravo,
//   2 Charlie). The player HUD at main+0x289c298..0x289c2ac loads [obj + 0x108], adds an index
//   term and 0x2388c (8 for the local player, as ScarletNX worked out), and reads the team at
//   +0x6b8 to pick set[team] (same 0x2b8 / 0x12c). The static object behind 0x5f2c560 was
//   found by ScarletNX at run time (no adrp+ldr reference to that slot exists): unverified here.
// Presence (inkypaint_presence.c):
// - the content mode at [[[[0x5f31158]] + 0xd0] + 0x48] + 0x134c (0 the base game, 1 and 2 the
//   DLC's): read the same way at main+0x20ca8dc..0x20ca904.
// - the scene's name at [[[0x5f2cc38]] + 0x2a0] (Plaza, Vss_Hiagari04, Cop_Shakeup) and the versus
//   info at [[[[0x5f443f8]] + 0xd0] + 0x6688] (mode +0x38, rule +0x3c, stage +0x40): ScarletNX's
//   run-time finding on 12.0.1; the slots are verified, the field offsets were not found by a
//   static search here (the accesses go through calls). The reads are best effort and checked.
constexpr std::string_view kS3Build1201 = "90550d9101b015325e1a1c2d4195adb462422d52";
struct GotSlot { uint64_t slot, target; };
constexpr GotSlot kTeamColorSlot{0x5f30490, 0x6065160};
constexpr GotSlot kPlayersSlot{0x5f2c560, 0x60572d0};
constexpr GotSlot kSceneSlot{0x5f2cc38, 0x606e378};
constexpr GotSlot kContentSlot{0x5f31158, 0x6101598};
constexpr GotSlot kVersusSlot{0x5f443f8, 0x61025e8};

bool build_is(std::string_view id, std::string_view want) {
    if (id.size() < want.size()) return false;
    for (size_t i = 0; i < want.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(id[i])) != want[i]) return false;
    return true;
}

} // namespace

bool request_launcher_quit() {
    const auto path = launcher_file(".quit-request");
    if (path.empty()) return false;
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        std::cerr << "[PC launcher] Escape: a close request is still waiting for the launcher\n";
        return true;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out || !out.flush()) {
        out.close();
        std::filesystem::remove(path, ec);
        std::cerr << "[RED] [PC launcher] Escape: the close request could not be written to " << path.string() << "\n";
        return false;
    }
    std::cerr << "[PC launcher] Escape asked the launcher whether to close the game\n";
    return true;
}

class GameStatus {
public:
    GameStatus(GuestArena &arena, uint64_t base) : arena_(arena), base_(base) {
        if (const char *t = std::getenv("DM_TITLE_ID"); t && *t) title_ = std::strtoull(t, nullptr, 16);
        presence_path_ = launcher_file(".presence.json");
        thread_ = std::thread([this] { run(); });
    }
    ~GameStatus() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
        remove_presence();
    }

private:
    uint64_t read64(uint64_t addr) const {
        uint64_t v = 0;
        if (!addr) return 0;
        const auto s = arena_.readable_prefix(addr, 8);
        if (s.size() != 8) return 0;
        std::memcpy(&v, s.data(), 8);
        return v;
    }
    bool read32(uint64_t addr, int32_t &out) const {
        if (!addr) return false;
        const auto s = arena_.readable_prefix(addr, 4);
        if (s.size() != 4) return false;
        std::memcpy(&out, s.data(), 4);
        return true;
    }
    // [object + off], object a pointer that may be null
    uint64_t follow(uint64_t object, uint64_t off) const { return object ? read64(object + off) : 0; }
    int read_int(uint64_t object, uint64_t off) const {
        int32_t v = -1;
        return object && read32(object + off, v) ? v : -1;
    }
    // A NUL-terminated printable name of at most 64 bytes, or empty.
    std::string read_name(uint64_t addr) const {
        if (!addr) return {};
        const auto s = arena_.readable_prefix(addr, 65);
        std::string name;
        for (uint8_t c : s) {
            if (!c) return name;
            if (c < 32 || c > 126) return {};
            name.push_back(static_cast<char>(c));
        }
        return {};
    }
    uint64_t slot(GotSlot s) const { return read64(base_ + s.slot); }

    void team_light() {
        const uint64_t player = follow(follow(slot(kPlayersSlot), 0x108), 8);
        const int team = read_int(player, 0x6b8);
        if (team < 0 || team > 2) return; // no player, or no team: keep the last colour
        const uint64_t mgr = read64(slot(kTeamColorSlot));
        if (!mgr) return;
        const auto s = arena_.readable_prefix(mgr + 0x2b8 + uint64_t(team) * 0x12c + 0x110, 16);
        if (s.size() != 16) return;
        float rgba[4];
        std::memcpy(rgba, s.data(), sizeof rgba);
        const uint32_t rgb = team_rgb(rgba);
        if (!rgb) return; // not filled yet
        if (rgb != shown_rgb_) {
            std::fprintf(stderr, "[PC HID] team %d ink colour %06x on the gamepad light\n", team, unsigned(rgb));
            shown_rgb_ = rgb;
        }
        sdl3_gamepad().set_led(rgb);
    }

    GamePresence sample() const {
        GamePresence p;
        p.scene = read_name(follow(read64(slot(kSceneSlot)), 0x2a0));
        p.content = read_int(follow(follow(read64(slot(kContentSlot)), 0xd0), 0x48), 0x134c);
        if (p.scene.starts_with("Vss_")) {
            const uint64_t v = follow(follow(read64(slot(kVersusSlot)), 0xd0), 0x6688);
            p.mode = read_int(v, 0x38);
            p.rule = read_int(v, 0x3c);
            p.stage_id = read_int(v, 0x40);
        }
        return p;
    }

    void presence() {
        if (presence_path_.empty()) return;
        if (!global_kbm_input().settings().discord_presence_status) {
            remove_presence();
            return;
        }
        const GamePresence now = sample();
        const uint64_t now_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        const bool changed = !written_ms_ || !(now == last_);
        if (now.scene != last_.scene || !written_ms_)
            std::cerr << "[PC presence] scene " << (now.scene.empty() ? "(unknown)" : now.scene) << " rule " << now.rule << "\n";
        // The launcher drops a status older than 15 s (presencescene.cpp parseStatus), so an
        // unchanged one is written again every 5 s as a heartbeat.
        if (!changed && now_ms >= written_ms_ && now_ms - written_ms_ < 5000) return;
        if (replace_file(presence_path_, game_presence_json(title_, own_pid(), now_ms, now))) {
            last_ = now;
            written_ms_ = now_ms;
        }
    }

    void remove_presence() {
        if (!written_ms_) return;
        std::error_code ec;
        std::filesystem::remove(presence_path_, ec);
        written_ms_ = 0;
        last_ = {};
    }

    void run() {
        for (unsigned tick = 0;; ++tick) {
            team_light();
            if (tick % 4 == 0) presence();
            std::unique_lock lock(mutex_);
            if (wake_.wait_for(lock, std::chrono::milliseconds(250), [this] { return stop_; })) return;
        }
    }

    GuestArena &arena_;
    const uint64_t base_;
    uint64_t title_ = 0x0100C2500FC20000ull;
    std::filesystem::path presence_path_;
    GamePresence last_;
    uint64_t written_ms_ = 0;
    uint32_t shown_rgb_ = 0xffffffffu;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::thread thread_;
};

void GameStatusDeleter::operator()(GameStatus *status) const { delete status; }

GameStatusHandle start_game_status(GuestArena &arena, std::string_view main_build_id, uint64_t main_base) {
    if (!build_is(main_build_id, kS3Build1201)) return {};
    for (const auto &s : {kTeamColorSlot, kPlayersSlot, kSceneSlot, kContentSlot, kVersusSlot}) {
        uint64_t v = 0;
        const auto bytes = arena.readable_prefix(main_base + s.slot, 8);
        if (bytes.size() == 8) std::memcpy(&v, bytes.data(), 8);
        if (v != main_base + s.target) {
            std::cerr << "[RED] [PC status] Splatoon 3 12.0.1 GOT slot 0x" << std::hex << s.slot << " holds 0x" << v
                      << ", not main+0x" << s.target << std::dec << ": no presence or team light\n";
            return {};
        }
    }
    std::cerr << "[PC status] Splatoon 3 12.0.1 presence and team light reader started\n";
    return GameStatusHandle(new GameStatus(arena, main_base));
}

} // namespace pc_aot
