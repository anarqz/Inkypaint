// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_arena.h"
#include "guest_runtime.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nx/nx_online.h>

// Native plugins of mods: <mods folder>/<mod>/plugin/*.dll (*.so). The API is dm/pc/aot/plugin/nx; how to write and allow
// one is dm/pc/PLUGINS.md. A plugin runs with the player's rights, so none is loaded unless its mod is named in
// plugins.txt beside the mods folder or in DM_PLUGINS.
namespace pc_aot::plugins {

struct Host {
    GuestArena &arena;
    GuestRuntime &runtime;
    std::filesystem::path mods_dir;
    std::string mods_off;       // names separated by '/', as DM_MODS_OFF
    std::string game_version;   // "" when the build is not known
    uint64_t program_id = 0;
};

// Loads the allowed plugins of the mods that are on. Before the game's overrides are installed.
void load(const Host &host);
bool any();

// The game's modules, for guest_symbol, module_base and on_module_loaded.
void add_module(std::string_view name, uint64_t base, uint64_t size);
// An SDK function the runtime can replace, and its replacement (null: none). Returns what to install at `address`: the
// override of a plugin, or `service` as it came.
GuestFn install(std::string_view name, uint64_t address, GuestFn service);
// A function the runtime knows and leaves alone.
void add_import(std::string_view name, uint64_t address);
// Every module and symbol is known: installs the rest of the overrides and runs on_game_loaded.
void game_loaded();
// The game's first instruction comes next: from here on override_address is refused.
void game_starts();

void guest_frame(Ctx &context);
// Once, whichever way the program ends.
void on_exit();

// The text to draw over the picture now, empty when there is none. Read by the window's backend at every frame.
std::string notice();

// ---- the "online" and "delivery" extensions, for the account, network and friends services
bool online();                                 // a plugin provides them
std::optional<NxOnlinePlayer> online_player();  // name[] always ends in 0
std::string online_token();
bool online_route(const std::string &host, uint16_t port, std::string &to_host, uint16_t &to_port);
std::vector<uint8_t> online_authority();
std::optional<std::vector<NxOnlineFriend>> online_friends();
std::filesystem::path delivery_folder();

} // namespace pc_aot::plugins
