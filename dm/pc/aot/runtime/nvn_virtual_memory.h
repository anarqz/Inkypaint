// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>

namespace pc_aot {
class GuestArena;

// A GPU-only address space. Virtual mappings refer to the game's existing
// physical storage, at NVN's page granularity on every host platform.
class NvnVirtualMemory {
public:
    struct Mapping {
        uint64_t offset, size;
        uint64_t owner, address; // Zero owner unmaps this range.
    };

    uint64_t reserve(uint64_t owner, uint64_t size);
    void release(uint64_t owner);
    bool map(uint64_t base, std::span<const Mapping> requests);
    uint64_t generation() const noexcept { return generation_.load(std::memory_order_acquire); }
    bool lookup_contiguous_run(uint64_t address, uint64_t size,
                               uint64_t &out_vstart, uint64_t &out_vend, uint64_t &out_phys_base);
    uint64_t contiguous_backing(uint64_t address, uint64_t size);
    bool download(GuestArena &arena, uint64_t address, std::span<uint8_t> destination);
    bool upload(GuestArena &arena, uint64_t address, std::span<const uint8_t> source);

private:
    struct Run { uint64_t end, owner, address; };
    struct Pool {
        uint64_t owner, size;
        std::map<uint64_t, Run> mapped;
    };

    static void replace(Pool &pool, const Mapping &mapping);
    void release_locked(uint64_t owner);

    std::mutex mutex_;
    std::map<uint64_t, Pool> pools_;
    std::atomic<uint64_t> generation_{1};
};

} // namespace pc_aot
