// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the runtime tells the launcher and the controller about the running game:
// - <DM_WORK_DIR>/<DM_TITLE_ID>.presence.json, the scene for the launcher's Discord rich presence;
// - the team ink colour on the light bar of a DualSense / DualShock 4 (SDL_SetGamepadLED);
// - <DM_WORK_DIR>/<DM_TITLE_ID>.quit-request, Escape asking the launcher whether to close the game.
// The guest reads are Splatoon 3 12.0.1 only (build-gated in game_status.cpp).

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

namespace pc_aot {

class GuestArena;

// What <id>.presence.json says (schema version 1, read by src/launcher-qt/presencescene.cpp
// parseStatus). -1 is unknown for content, rule, mode and stage_id.
struct GamePresence {
    std::string scene;
    int content = -1, rule = -1, mode = -1, stage_id = -1;
    bool operator==(const GamePresence &) const = default;
};

// The JSON, one line. The scene keeps only printable ASCII, escaped for JSON.
inline std::string game_presence_json(uint64_t title, long pid, uint64_t unix_ms, const GamePresence &p) {
    std::string scene;
    for (char ch : p.scene) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 32 || c > 126) continue;
        if (c == '"' || c == '\\') scene.push_back('\\');
        scene.push_back(static_cast<char>(c));
    }
    char head[160];
    std::snprintf(head, sizeof head, "{\"version\":1,\"title\":\"%016llX\",\"pid\":%ld,\"updated_ms\":%llu,\"scene\":\"",
                  static_cast<unsigned long long>(title), pid, static_cast<unsigned long long>(unix_ms));
    char tail[128];
    std::snprintf(tail, sizeof tail, "\",\"content\":%d,\"rule\":%d,\"mode\":%d,\"stage_id\":%d}\n", p.content, p.rule,
                  p.mode, p.stage_id);
    return std::string(head) + scene + tail;
}

// The colour (0xRRGGBB) of RGBA floats 0..1, as the light bar shows it.
inline uint32_t team_rgb(const float rgba[4]) {
    auto byte = [](float c) -> uint32_t {
        return !(c > 0.0f) ? 0u : c >= 1.0f ? 255u : static_cast<uint32_t>(c * 255.0f + 0.5f);
    };
    return byte(rgba[0]) << 16 | byte(rgba[1]) << 8 | byte(rgba[2]);
}

// Escape with the mouse free and the in-game overlay closed: when the launcher started the game
// (DM_WORK_DIR and DM_TITLE_ID set), leave <work>/<title>.quit-request for it to ask the player.
// True when the request is there (made now or still pending); false when the key should go on
// as usual (not started by the launcher, or the file could not be made).
bool request_launcher_quit();

// Starts the reader thread for the game's presence and team colour when the main module is a
// build it knows (Splatoon 3 12.0.1). The returned object stops it and removes the presence file.
class GameStatus;
struct GameStatusDeleter { void operator()(GameStatus *) const; };
using GameStatusHandle = std::unique_ptr<GameStatus, GameStatusDeleter>;
GameStatusHandle start_game_status(GuestArena &arena, std::string_view main_build_id, uint64_t main_base);

} // namespace pc_aot
