// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_virtual_memory.h"

#include "guest_arena.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <vector>

namespace pc_aot {
namespace {
constexpr uint64_t PageSize = 0x1000;
// Use addresses above the guest CPU arena, within the GPU's address range.
constexpr uint64_t VirtualBase = uint64_t(1) << 39;
constexpr uint64_t VirtualEnd = uint64_t(1) << 40;
} // namespace

uint64_t NvnVirtualMemory::reserve(uint64_t owner, uint64_t size) {
    if (!owner || !size || size % PageSize || size > VirtualEnd - VirtualBase) return 0;
    std::lock_guard lock(mutex_);
    uint64_t address = VirtualBase;
    for (const auto &[base, pool] : pools_) {
        if (pool.owner == owner) continue;
        if (size <= base - address) break;
        address = base + pool.size;
    }
    if (size > VirtualEnd - address) return 0;
    release_locked(owner);
    pools_.emplace(address, Pool{owner, size, {}});
    generation_.fetch_add(1, std::memory_order_release);
    return address;
}

void NvnVirtualMemory::release(uint64_t owner) {
    std::lock_guard lock(mutex_);
    release_locked(owner);
    generation_.fetch_add(1, std::memory_order_release);
}

void NvnVirtualMemory::release_locked(uint64_t owner) {
    std::erase_if(pools_, [owner](const auto &entry) { return entry.second.owner == owner; });
    for (auto &[base, pool] : pools_)
        std::erase_if(pool.mapped, [owner](const auto &entry) { return entry.second.owner == owner; });
}

void NvnVirtualMemory::replace(Pool &pool, const Mapping &mapping) {
    auto &runs = pool.mapped;
    const auto start = mapping.offset;
    const auto end = start + mapping.size;
    auto next = runs.lower_bound(start);
    if (next != runs.begin() && std::prev(next)->second.end > start) --next;

    while (next != runs.end() && next->first < end) {
        const auto [old_start, old] = *next;
        next = runs.erase(next);
        if (old_start < start) runs.emplace(old_start, Run{start, old.owner, old.address});
        if (old.end > end)
            runs.emplace(end, Run{old.end, old.owner, old.address + (end - old_start)});
    }
    if (!mapping.owner) return;

    auto current = runs.emplace(start, Run{end, mapping.owner, mapping.address}).first;
    const auto adjacent = [](const auto &left, const auto &right) {
        const auto &[left_start, a] = left;
        const auto &[right_start, b] = right;
        return a.end == right_start && a.owner == b.owner &&
            a.address + a.end - left_start == b.address;
    };
    if (current != runs.begin()) {
        auto previous = std::prev(current);
        if (adjacent(*previous, *current)) {
            previous->second.end = end;
            runs.erase(current);
            current = previous;
        }
    }
    const auto following = std::next(current);
    if (following != runs.end() && adjacent(*current, *following)) {
        current->second.end = following->second.end;
        runs.erase(following);
    }
}

bool NvnVirtualMemory::map(uint64_t base, std::span<const Mapping> requests) {
    std::lock_guard lock(mutex_);
    const auto found = pools_.find(base);
    if (found == pools_.end()) return false;
    auto &pool = found->second;
    for (const auto &request : requests)
        if (!request.size || (request.offset | request.size) % PageSize ||
            request.offset > pool.size || request.size > pool.size - request.offset)
            return false;
    for (const auto &request : requests) replace(pool, request);
    generation_.fetch_add(1, std::memory_order_release);
    return true;
}

namespace {
struct VmTlsEntry {
    const NvnVirtualMemory *vm = nullptr;
    uint64_t gen = 0;
    uint64_t vstart = 0;
    uint64_t vend = 0;
    uint64_t phys_base = 0;
};
} // namespace

bool NvnVirtualMemory::lookup_contiguous_run(uint64_t address, uint64_t size,
                                             uint64_t &out_vstart, uint64_t &out_vend,
                                             uint64_t &out_phys_base) {
    if (address < VirtualBase) {
        out_vstart = address;
        out_vend = address + size;
        out_phys_base = address;
        return true;
    }
    const uint64_t gen = generation_.load(std::memory_order_acquire);
    thread_local VmTlsEntry tls_hot{};
    if (tls_hot.vm == this && tls_hot.gen == gen && address >= tls_hot.vstart &&
        address < tls_hot.vend && size <= tls_hot.vend - address) [[likely]] {
        out_vstart = tls_hot.vstart;
        out_vend = tls_hot.vend;
        out_phys_base = tls_hot.phys_base;
        return true;
    }
    thread_local std::array<VmTlsEntry, 64> tls_cache{};
    const size_t slot_idx = ((address >> 16) ^ (address >> 24)) & 63u;
    const auto &e = tls_cache[slot_idx];
    if (e.vm == this && e.gen == gen && address >= e.vstart && address < e.vend &&
        size <= e.vend - address) {
        tls_hot = e;
        out_vstart = e.vstart;
        out_vend = e.vend;
        out_phys_base = e.phys_base;
        return true;
    }
    std::lock_guard lock(mutex_);
    const auto after = pools_.upper_bound(address);
    if (after == pools_.begin()) return false;
    const auto &[base, pool] = *std::prev(after);
    const auto offset = address - base;
    const auto next = pool.mapped.upper_bound(offset);
    if (offset >= pool.size || next == pool.mapped.begin()) return false;
    const auto &[start, run] = *std::prev(next);
    if (offset >= run.end || size > run.end - offset) return false;
    out_vstart = base + start;
    out_vend = base + run.end;
    out_phys_base = run.address;
    const uint64_t cur_gen = generation_.load(std::memory_order_relaxed);
    const VmTlsEntry fresh{this, cur_gen, out_vstart, out_vend, out_phys_base};
    tls_hot = fresh;
    tls_cache[slot_idx] = fresh;
    return true;
}

uint64_t NvnVirtualMemory::contiguous_backing(uint64_t address, uint64_t size) {
    if (address < VirtualBase) return address;
    uint64_t vs = 0, ve = 0, pb = 0;
    if (!lookup_contiguous_run(address, size, vs, ve, pb)) return 0;
    return pb + (address - vs);
}

bool NvnVirtualMemory::download(GuestArena &arena, uint64_t address, std::span<uint8_t> destination) {
    if (address < VirtualBase) {
        const auto source = arena.readable_prefix(address, destination.size());
        if (source.size() != destination.size()) return false;
        std::memmove(destination.data(), source.data(), destination.size());
        return true;
    }
    // Fast lock-free path for contiguous virtual runs (covers 99.9%+ of UBO & bindless handle reads).
    uint64_t vs = 0, ve = 0, pb = 0;
    if (lookup_contiguous_run(address, destination.size(), vs, ve, pb)) {
        const auto source = arena.readable_prefix(pb + (address - vs), destination.size());
        if (source.size() != destination.size()) return false;
        std::memmove(destination.data(), source.data(), destination.size());
        return true;
    }

    std::lock_guard lock(mutex_);
    const auto after = pools_.upper_bound(address);
    if (after == pools_.begin()) return false;
    const auto &[base, pool] = *std::prev(after);
    const auto start = address - base;
    if (start >= pool.size || destination.size() > pool.size - start) return false;
    const auto end = start + destination.size();
    auto next = pool.mapped.upper_bound(start);
    if (next != pool.mapped.begin() && std::prev(next)->second.end > start) --next;
    for (auto offset = start; offset < end;) {
        if (next == pool.mapped.end() || next->first > offset) {
            const auto stop = next == pool.mapped.end() ? end : std::min(end, next->first);
            std::ranges::fill(destination.subspan(offset - start, stop - offset), uint8_t{0});
            offset = stop;
        } else {
            const auto &[run_start, run] = *next++;
            const auto count = std::min(end, run.end) - offset;
            const auto source = arena.readable_prefix(run.address + offset - run_start, count);
            if (source.size() != count) return false;
            std::memmove(destination.data() + offset - start, source.data(), count);
            offset += count;
        }
    }
    return true;
}

bool NvnVirtualMemory::upload(GuestArena &arena, uint64_t address, std::span<const uint8_t> source) {
    if (address < VirtualBase) {
        const auto destination = arena.writable(address, source.size());
        if (destination.size() != source.size()) return false;
        std::memmove(destination.data(), source.data(), source.size());
        return true;
    }

    std::lock_guard lock(mutex_);
    const auto after = pools_.upper_bound(address);
    if (after == pools_.begin()) return false;
    const auto &[base, pool] = *std::prev(after);
    const auto start = address - base;
    if (start >= pool.size || source.size() > pool.size - start) return false;
    const auto end = start + source.size();
    const auto before = pool.mapped.upper_bound(start);
    if (before == pool.mapped.begin()) return false;

    // Packaged uploads require backing for the entire texture. Validate the
    // range before copying so a missing page cannot leave a partial upload.
    struct Copy { std::span<uint8_t> destination; size_t source_offset; };
    std::vector<Copy> copies;
    auto run = std::prev(before);
    for (auto offset = start; offset < end; ++run) {
        if (run == pool.mapped.end() || run->first > offset || run->second.end <= offset)
            return false;
        const auto &mapping = run->second;
        const auto size = std::min(end, mapping.end) - offset;
        const auto destination = arena.writable(mapping.address + (offset - run->first), size);
        if (destination.size() != size) return false;
        copies.push_back({destination, size_t(offset - start)});
        offset += size;
    }
    // Overlapping logical and physical allocations must retain the source
    // bytes until the last run is copied.
    std::vector<uint8_t> snapshot;
    const auto source_address = reinterpret_cast<uintptr_t>(source.data());
    if (copies.size() > 1 && std::ranges::any_of(copies, [&](const auto &copy) {
        const auto destination = reinterpret_cast<uintptr_t>(copy.destination.data());
        return destination < source_address + source.size() &&
               source_address < destination + copy.destination.size();
    })) {
        snapshot.assign(source.begin(), source.end());
        source = snapshot;
    }
    for (const auto &copy : copies)
        std::memmove(copy.destination.data(), source.data() + copy.source_offset, copy.destination.size());
    return true;
}
} // namespace pc_aot
