// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "horizon_boot.h"

#include <string_view>

namespace pc_aot {

inline constexpr uint64_t BootStackBase = 0x1085400000;
inline constexpr uint64_t BootStackSize = 0x100000;
inline constexpr uint64_t BootTlsBase = 0x85404000;
inline constexpr uint32_t BootThreadHandle = 0x1001;
inline constexpr uint64_t BootThreadId = 0x51;

struct StartupPhase {
    std::string name, module;
    uint64_t offset;
};

std::vector<StartupPhase> read_startup(const std::filesystem::path &path, bool overrides = false);
void initialize_main_thread(GuestArena &arena, Ctx &context);
void startup_arguments(Ctx &context, std::string_view phase);

} // namespace pc_aot
