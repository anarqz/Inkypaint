// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_arena.h"
#include "guest_runtime.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string_view>

namespace pc_aot {

// Serves Horizon shared fonts (nn::pl::* and ScalableFontEngine::LoadFont BFTTF unwrap)
// mapped directly into the 512 GiB guest fastmem arena.
class SharedFontService {
public:
    static constexpr uint64_t ArenaBase = 0x3800000000ull;
    static constexpr size_t FontTypes = 6;

    struct FontMapping {
        uint64_t guest_addr = 0; // Points to 8-byte BFTTF header followed by raw TTF bytes.
        uint64_t total_size = 0; // 8 + ttf_size.
    };

    explicit SharedFontService(GuestArena &arena) : arena_(arena) {}

    FontMapping get(int type);
    bool is_bfttf_base(uint64_t addr);

    uint64_t orig_load_font = 0;

    static GuestFn override_for(std::string_view name);

private:
    FontMapping load_file(const char *path);
    FontMapping load_type(int type);

    GuestArena &arena_;
    std::mutex mutex_;
    uint64_t next_addr_ = ArenaBase;
    std::array<bool, FontTypes> loaded_{};
    std::array<FontMapping, FontTypes> fonts_{};
};

} // namespace pc_aot
