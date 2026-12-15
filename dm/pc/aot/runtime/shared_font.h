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
    static constexpr size_t EngineMethodCount = 23;
    static constexpr size_t EngineLockStripes = 64;

    struct FontMapping {
        uint64_t guest_addr = 0; // Points to 8-byte BFTTF header followed by raw TTF bytes.
        uint64_t total_size = 0; // 8 + ttf_size.
    };

    explicit SharedFontService(GuestArena &arena) : arena_(arena) {}

    FontMapping get(int type);
    bool is_bfttf_base(uint64_t addr);

    // Horizon's nn::font::TextureCache indexes per-core ScalableFontEngine slots using
    // GetCurrentCoreNumber() (0..2) without a lock, relying on Switch's 1-thread-per-core
    // scheduling. On PC, multiple guest threads with the same ideal core run concurrently
    // on host pthreads, so serialize ScalableFontEngine calls per guest engine instance.
    bool register_engine_orig(std::string_view name, uint64_t addr);
    uint64_t engine_orig(size_t index) const { return index < EngineMethodCount ? engine_origs_[index] : 0; }
    std::recursive_mutex &engine_lock(uint64_t engine_addr) {
        return engine_locks_[(engine_addr >> 5) & (EngineLockStripes - 1)];
    }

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
    std::array<uint64_t, EngineMethodCount> engine_origs_{};
    std::array<std::recursive_mutex, EngineLockStripes> engine_locks_{};
};

} // namespace pc_aot
