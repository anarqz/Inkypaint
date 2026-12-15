// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_arena.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pc_aot {
GuestArena::GuestArena(size_t size) : memory_(nullptr), size_(size), page_(0) {
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    page_ = info.dwPageSize;
#else
    const long page = sysconf(_SC_PAGESIZE);
    if (page > 0) page_ = static_cast<size_t>(page);
#endif
    if (!page_ || !size || size % page_) throw std::invalid_argument("Invalid AOT arena size");
#ifdef _WIN32
    if (!std::getenv("DM_PC_NO_WRITE_WATCH")) {
        memory_ = static_cast<uint8_t *>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS));
        if (memory_) write_watch_ = true;
    }
    if (!memory_)
        memory_ = static_cast<uint8_t *>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
#else
    void *base = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base != MAP_FAILED) memory_ = static_cast<uint8_t *>(base);
#endif
    if (!memory_) throw std::runtime_error("Could not reserve the AOT guest arena");
    publish_snapshot_locked();
}

void GuestArena::publish_snapshot_locked() {
    auto snap = std::make_unique<Snapshot>();
    snap->regions = regions_;
    snap->stack_mappings = stack_mappings_;
    const Snapshot *raw = snap.get();
    snapshots_.push_back(std::move(snap));
    snapshot_.store(raw, std::memory_order_release);
}

GuestArena::~GuestArena() {
#ifdef _WIN32
    VirtualFree(memory_, 0, MEM_RELEASE);
#else
    for (const auto &backing : image_backings_) {
        if (backing.fd >= 0) ::close(backing.fd);
    }
    munmap(memory_, size_);
#endif
}

size_t GuestArena::rounded(size_t size) const {
    const size_t remainder = size % page_;
    return remainder ? size + (page_ - remainder) : size;
}

std::vector<GuestArena::Region>::iterator GuestArena::validate(uint64_t address, size_t size) {
    if (!size || address % page_ || address >= size_ || size > size_ - address)
        throw std::invalid_argument("Invalid AOT guest mapping");
    const auto next = std::lower_bound(regions_.begin(), regions_.end(), address,
        [](const Region &region, uint64_t target) { return region.address < target; });
    if ((next != regions_.end() && address + rounded(size) > next->address) ||
        (next != regions_.begin() && (next - 1)->address + rounded((next - 1)->size) > address))
        throw std::invalid_argument("Overlapping AOT guest mappings");
    return next;
}

void GuestArena::commit(uint64_t address, size_t size, State state) {
    std::unique_lock lock(mutex_);
    commit_locked(address, size, state);
}

void GuestArena::commit_locked(uint64_t address, size_t size, State state) {
    if (state == State::Free) throw std::invalid_argument("Cannot commit a free AOT region");
    regions_.reserve(regions_.size() + 1);
    const auto next = validate(address, size);
#ifdef _WIN32
    const bool ok = VirtualAlloc(memory_ + address, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
    const bool ok = mprotect(memory_ + address, size, PROT_READ | PROT_WRITE) == 0;
#endif
    if (!ok) throw std::runtime_error("Could not commit AOT guest pages");
    regions_.insert(next, Region{address, size, state});
    publish_snapshot_locked();
}

void GuestArena::resize_heap(uint64_t address, size_t current, size_t size) {
    std::unique_lock lock(mutex_);
    if (current == size) return;
    if (!current) {
        commit_locked(address, size, State::Normal);
        return;
    }
    const auto region = std::lower_bound(regions_.begin(), regions_.end(), address,
        [](const Region &mapped, uint64_t target) { return mapped.address < target; });
    if (region == regions_.end() || region->address != address || region->size != current ||
        region->state != State::Normal || size % page_ || size > size_ - address ||
        (region + 1 != regions_.end() && address + size > (region + 1)->address))
        throw std::runtime_error("Invalid guest heap range");

    if (size < current && std::ranges::any_of(stack_mappings_, [&](const StackMapping &mapping) {
        return mapping.source < address + current && mapping.source + mapping.size > address + size;
    })) throw std::runtime_error("Could not shrink guest heap across a borrowed stack");

    if (size > current) {
        auto *start = memory_ + address + current;
#ifdef _WIN32
        const bool ok = VirtualAlloc(start, size - current, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
        const bool ok = mprotect(start, size - current, PROT_READ | PROT_WRITE) == 0;
#endif
        if (!ok) throw std::runtime_error("Could not grow guest heap");
    } else {
        auto *start = memory_ + address + size;
#ifdef _WIN32
        const bool ok = VirtualFree(start, current - size, MEM_DECOMMIT);
#else
        const bool ok = mmap(start, current - size, PROT_NONE,
                             MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED;
#endif
        if (!ok) throw std::runtime_error("Could not shrink guest heap");
    }
    if (size) region->size = size;
    else regions_.erase(region);
    publish_snapshot_locked();
}

bool GuestArena::map_stack(uint64_t destination, uint64_t source, size_t size) {
    if (!size || ((destination | source | size) & 0xfff) ||
        destination >= size_ || size > size_ - destination) return false;
    std::unique_lock lock(mutex_);
    const auto open = query_locked(destination);
    const auto backing = query_locked(source);
    // Horizon KMemoryState_FlagCanAlias permits svcMapMemory (thread alias stacks)
    // from both Normal heap/alias memory and RW CodeData (.data/.bss, matching dm/host/hle_svc.c).
    if (open.state != State::Free || size > open.size - (destination - open.address) ||
        (backing.state != State::Normal && backing.state != State::CodeData) || backing.permission != 3 ||
        size > backing.size - (source - backing.address))
        return false;

    // nxnative moves the stack into the SDK's stack region and reports the
    // borrowed source as inaccessible until it is unmapped.
    const auto first = destination & ~uint64_t(page_ - 1);
    const auto last = rounded(destination + size);
    for (const auto &region : regions_) {
        if (region.address >= last) break;
        if (region.address + region.size > first && region.state != State::Stack)
            return false;
    }
    regions_.reserve(regions_.size() + 1);
    stack_mappings_.reserve(stack_mappings_.size() + 1);
#ifdef _WIN32
    if (!VirtualAlloc(memory_ + first, last - first, MEM_COMMIT, PAGE_READWRITE)) return false;
#else
    if (mprotect(memory_ + first, last - first, PROT_READ | PROT_WRITE)) return false;
#endif
    std::memcpy(memory_ + destination, memory_ + source, size);
    const auto position = std::lower_bound(regions_.begin(), regions_.end(), destination,
        [](const Region &region, uint64_t address) { return region.address < address; });
    regions_.insert(position, Region{destination, size, State::Stack});
    stack_mappings_.push_back({destination, source, size});
    publish_snapshot_locked();
    return true;
}

bool GuestArena::unmap_stack(uint64_t destination, uint64_t source, size_t size) {
    std::unique_lock lock(mutex_);
    const auto mapping = std::find_if(stack_mappings_.begin(), stack_mappings_.end(),
        [&](const StackMapping &candidate) {
            return candidate.destination == destination && candidate.source == source && candidate.size == size;
        });
    if (mapping == stack_mappings_.end()) return false;
    const auto region = std::lower_bound(regions_.begin(), regions_.end(), destination,
        [](const Region &entry, uint64_t address) { return entry.address < address; });
    if (region == regions_.end() || region->address != destination || region->size != size ||
        region->state != State::Stack || !(region->permission & 1))
        return false;

    std::memcpy(memory_ + source, memory_ + destination, size);
    regions_.erase(region);
    stack_mappings_.erase(mapping);
    publish_snapshot_locked();

    const auto first = rounded(destination);
    const auto last = (destination + size) & ~uint64_t(page_ - 1);
    if (first < last) {
#ifdef _WIN32
        VirtualFree(memory_ + first, last - first, MEM_DECOMMIT);
#else
        // Sharing a physical edge page with a neighboring guest stack is
        // possible on Apple silicon. Reclaim only pages wholly in this stack.
        (void)mmap(memory_ + first, last - first, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    }
    return true;
}

bool GuestArena::map_process_memory(uint64_t destination, uint64_t source, size_t size) {
    if (!size || ((destination | source | size) & 0xfff) ||
        destination >= size_ || size > size_ - destination ||
        source >= size_ || size > size_ - source)
        return false;
    std::unique_lock lock(mutex_);
    const auto open = query_locked(destination);
    if (open.state != State::Free || size > open.size - (destination - open.address))
        return false;
    // Verify the entire source range is mapped and readable.
    uint64_t cursor = source;
    const uint64_t src_end = source + size;
    while (cursor < src_end) {
        const auto reg = query_locked(cursor);
        if (reg.state == State::Free || !(reg.permission & 1) || reg.size == 0) return false;
        cursor = std::min(src_end, reg.address + reg.size);
    }

    const auto first = destination & ~uint64_t(page_ - 1);
    const auto last = rounded(destination + size);
    for (const auto &region : regions_) {
        if (region.address >= last) break;
        if (region.address + region.size > first) return false;
    }

    bool shared = false;
#ifndef _WIN32
    // When the source lies inside a memfd-backed module image, map the exact same
    // physical pages read/write at destination (authentic Horizon svcMapProcessMemory).
    if ((destination % page_) == 0 && (source % page_) == 0 && (size % page_) == 0) {
        for (const auto &backing : image_backings_) {
            if (backing.fd >= 0 && source >= backing.address &&
                (source - backing.address) < backing.size &&
                size <= backing.size - (source - backing.address)) {
                const off_t off = static_cast<off_t>(source - backing.address);
                void *mapped = mmap(memory_ + destination, size, PROT_READ | PROT_WRITE,
                                    MAP_FIXED | MAP_SHARED, backing.fd, off);
                if (mapped != MAP_FAILED) {
                    shared = true;
                }
                break;
            }
        }
    }
#endif
    if (!shared) {
#ifdef _WIN32
        if (!VirtualAlloc(memory_ + first, last - first, MEM_COMMIT, PAGE_READWRITE)) return false;
#else
        if (mprotect(memory_ + first, last - first, PROT_READ | PROT_WRITE) != 0) return false;
#endif
        std::memcpy(memory_ + destination, memory_ + source, size);
    }

    regions_.reserve(regions_.size() + 1);
    alias_mappings_.reserve(alias_mappings_.size() + 1);
    const auto position = std::lower_bound(regions_.begin(), regions_.end(), destination,
        [](const Region &region, uint64_t address) { return region.address < address; });
    regions_.insert(position, Region{destination, size, State::AliasCode, 3, 0});
    alias_mappings_.push_back({destination, source, size, shared});
    publish_snapshot_locked();
    return true;
}

bool GuestArena::unmap_process_memory(uint64_t destination, uint64_t source, size_t size) {
    if (!size || ((destination | source | size) & 0xfff)) return false;
    std::unique_lock lock(mutex_);
    const auto mapping = std::find_if(alias_mappings_.begin(), alias_mappings_.end(),
        [&](const AliasMapping &cand) {
            return cand.destination == destination && cand.source == source && cand.size == size;
        });
    if (mapping == alias_mappings_.end()) return false;
    const auto region = std::lower_bound(regions_.begin(), regions_.end(), destination,
        [](const Region &entry, uint64_t address) { return entry.address < address; });
    if (region == regions_.end() || region->address != destination || region->size != size ||
        region->state != State::AliasCode)
        return false;

    if (!mapping->shared) {
        // Sync any writes made through the non-shared alias back into the source pages.
        const auto sfirst = source & ~uint64_t(page_ - 1);
        const auto slast = rounded(source + size);
#ifdef _WIN32
        DWORD old_prot = 0;
        VirtualProtect(memory_ + sfirst, slast - sfirst, PAGE_READWRITE, &old_prot);
        std::memcpy(memory_ + source, memory_ + destination, size);
        VirtualProtect(memory_ + sfirst, slast - sfirst, old_prot, &old_prot);
#else
        mprotect(memory_ + sfirst, slast - sfirst, PROT_READ | PROT_WRITE);
        std::memcpy(memory_ + source, memory_ + destination, size);
#endif
    }

    regions_.erase(region);
    alias_mappings_.erase(mapping);
    publish_snapshot_locked();

    const auto first = rounded(destination);
    const auto last = (destination + size) & ~uint64_t(page_ - 1);
    if (first < last) {
#ifdef _WIN32
        VirtualFree(memory_ + first, last - first, MEM_DECOMMIT);
#else
        (void)mmap(memory_ + first, last - first, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    }
    return true;
}

bool GuestArena::map_physical_memory(uint64_t address, size_t size, int64_t *delta_bytes) {
    if (delta_bytes) *delta_bytes = 0;
    if (!size || ((address | size) & 0xfff) || address >= size_ || size > size_ - address)
        return false;
    std::unique_lock lock(mutex_);
    const uint64_t end = address + size;
    // Refuse if any overlapping region is not Normal (cannot clobber Code/Stack/AliasCode/etc.).
    for (const auto &reg : regions_) {
        if (reg.address >= end) break;
        if (reg.address + reg.size <= address) continue;
        if (reg.state != State::Normal) return false;
    }

    // Collect newly mapped subranges [s, e) that are currently Free inside [address, end).
    std::vector<std::pair<uint64_t, uint64_t>> gaps;
    uint64_t cursor = address;
    for (const auto &reg : regions_) {
        if (reg.address >= end) break;
        const uint64_t rend = reg.address + reg.size;
        if (rend <= cursor) continue;
        if (reg.address > cursor) gaps.emplace_back(cursor, std::min(end, reg.address));
        cursor = std::max(cursor, std::min(end, rend));
    }
    if (cursor < end) gaps.emplace_back(cursor, end);

    const auto first = address & ~uint64_t(page_ - 1);
    const auto last = rounded(end);
#ifdef _WIN32
    if (!VirtualAlloc(memory_ + first, last - first, MEM_COMMIT, PAGE_READWRITE)) return false;
#else
    if (mprotect(memory_ + first, last - first, PROT_READ | PROT_WRITE) != 0) return false;
#endif
    int64_t added = 0;
    for (const auto &[gs, ge] : gaps) {
        std::memset(memory_ + gs, 0, static_cast<size_t>(ge - gs));
        added += static_cast<int64_t>(ge - gs);
    }

    // Merge [address, end) into regions_ (coalescing adjacent/overlapping State::Normal regions with perm==3, attr==0).
    std::vector<Region> updated;
    updated.reserve(regions_.size() + 2);
    bool inserted = false;
    for (const auto &reg : regions_) {
        const uint64_t rend = reg.address + reg.size;
        if (rend <= address) {
            updated.push_back(reg);
            continue;
        }
        if (reg.address >= end) {
            if (!inserted) {
                updated.push_back(Region{address, size, State::Normal, 3, 0});
                inserted = true;
            }
            updated.push_back(reg);
            continue;
        }
        // Overlapping Normal region: keep any part before address or after end.
        if (reg.address < address) {
            updated.push_back(Region{reg.address, address - reg.address, reg.state, reg.permission, reg.attribute});
        }
        if (!inserted) {
            updated.push_back(Region{address, size, State::Normal, 3, 0});
            inserted = true;
        }
        if (rend > end) {
            updated.push_back(Region{end, rend - end, reg.state, reg.permission, reg.attribute});
        }
    }
    if (!inserted) updated.push_back(Region{address, size, State::Normal, 3, 0});

    // Coalesce adjacent identical Normal regions.
    std::vector<Region> merged;
    merged.reserve(updated.size());
    for (const auto &reg : updated) {
        if (!merged.empty() && merged.back().state == reg.state &&
            merged.back().permission == reg.permission && merged.back().attribute == reg.attribute &&
            merged.back().address + merged.back().size == reg.address) {
            merged.back().size += reg.size;
        } else {
            merged.push_back(reg);
        }
    }
    regions_.swap(merged);
    publish_snapshot_locked();
    if (delta_bytes) *delta_bytes = added;
    return true;
}

bool GuestArena::unmap_physical_memory(uint64_t address, size_t size, int64_t *delta_bytes) {
    if (delta_bytes) *delta_bytes = 0;
    if (!size || ((address | size) & 0xfff) || address >= size_ || size > size_ - address)
        return false;
    std::unique_lock lock(mutex_);
    const uint64_t end = address + size;
    for (const auto &reg : regions_) {
        if (reg.address >= end) break;
        if (reg.address + reg.size <= address) continue;
        if (reg.state != State::Normal) return false;
    }
    for (const auto &sm : stack_mappings_) {
        if (sm.source < end && sm.source + sm.size > address) return false;
    }

    int64_t removed = 0;
    std::vector<Region> updated;
    updated.reserve(regions_.size() + 1);
    for (const auto &reg : regions_) {
        const uint64_t rend = reg.address + reg.size;
        if (rend <= address || reg.address >= end) {
            updated.push_back(reg);
            continue;
        }
        const uint64_t cut_start = std::max(reg.address, address);
        const uint64_t cut_end = std::min(rend, end);
        removed += static_cast<int64_t>(cut_end - cut_start);
        if (reg.address < address)
            updated.push_back(Region{reg.address, address - reg.address, reg.state, reg.permission, reg.attribute});
        if (rend > end)
            updated.push_back(Region{end, rend - end, reg.state, reg.permission, reg.attribute});
    }
    regions_.swap(updated);
    publish_snapshot_locked();

    // Reclaim host pages wholly inside [address, end) that have no remaining region overlapping them.
    const uint64_t first = rounded(address);
    const uint64_t last = end & ~uint64_t(page_ - 1);
    if (first < last && removed > 0) {
#ifdef _WIN32
        VirtualFree(memory_ + first, last - first, MEM_DECOMMIT);
#else
        (void)mmap(memory_ + first, last - first, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    }
    if (delta_bytes) *delta_bytes = -removed;
    return true;
}

bool GuestArena::mapped_range(Region region, uint64_t address, size_t size) const {
    constexpr size_t guest_page = 0x1000;
    return size && address % guest_page == 0 && size % guest_page == 0 && region.state != State::Free && !(region.attribute & 1) &&
           size <= region.size - (address - region.address);
}

bool GuestArena::protect(uint64_t address, size_t size, uint32_t permission) {
    std::unique_lock lock(mutex_);
    const auto region = query_locked(address);
    if (!mapped_range(region, address, size)) return false;
    const auto actual = std::upper_bound(regions_.begin(), regions_.end(), address,
        [](uint64_t target, const Region &mapped) { return target < mapped.address; });
    return update_mapping(*(actual - 1), address, size, permission, region.attribute);
}

bool GuestArena::set_attribute(uint64_t address, size_t size, uint32_t mask, uint32_t value) {
    std::unique_lock lock(mutex_);
    const auto region = query_locked(address);
    if (!mapped_range(region, address, size)) return false;
    const auto actual = std::upper_bound(regions_.begin(), regions_.end(), address,
        [](uint64_t target, const Region &mapped) { return target < mapped.address; });
    return update_mapping(*(actual - 1), address, size, region.permission, (region.attribute & ~mask) | (value & mask));
}

bool GuestArena::update_mapping(Region old, uint64_t address, size_t size, uint32_t permission, uint32_t attribute) {
    if (old.permission == permission && old.attribute == attribute) return true;
    auto updated = regions_;
    const auto slot = std::lower_bound(updated.begin(), updated.end(), old.address,
        [](const Region &region, uint64_t target) { return region.address < target; });
    const auto index = slot - updated.begin();
    updated.erase(slot);
    std::vector<Region> parts;
    if (address > old.address)
        parts.push_back({old.address, address - old.address, old.state, old.permission, old.attribute});
    parts.push_back({address, size, old.state, permission, attribute});
    const auto end = address + size;
    if (end < old.address + old.size)
        parts.push_back({end, old.address + old.size - end, old.state, old.permission, old.attribute});
    updated.insert(updated.begin() + index, parts.begin(), parts.end());

    if (old.permission != permission) {
        // Guest permissions follow Horizon's 4 KiB pages. On hosts with
        // larger pages, the physical backing of a split page must allow the
        // union of its guest regions. QueryMemory and HLE copy checks use
        // the precise guest permissions kept in regions_.
        const auto physical_permissions = [&](const auto &regions, uint64_t page) {
            uint32_t result = 0;
            for (const auto &region : regions) {
                if (region.address >= page + page_) break;
                if (region.address + region.size > page) result |= region.permission & 3;
            }
            return result;
        };
        const auto apply = [&](uint64_t at, uint64_t length, uint32_t access) {
            // Guest code is read as data on the host.
#ifdef _WIN32
            DWORD previous = 0;
            const DWORD mode = access & 2 ? PAGE_READWRITE : access & 1 ? PAGE_READONLY : PAGE_NOACCESS;
            return VirtualProtect(memory_ + at, length, mode, &previous) != 0;
#else
            int mode = PROT_NONE;
            if (access & 1) mode |= PROT_READ;
            if (access & 2) mode |= PROT_WRITE;
            return mprotect(memory_ + at, length, mode) == 0;
#endif
        };

        struct Change { uint64_t address, size; uint32_t before, after; };
        std::array<Change, 3> changes{};
        size_t count = 0;
        const auto add = [&](uint64_t at, uint64_t length, uint32_t before, uint32_t after) {
            if (length && before != after) changes[count++] = {at, length, before, after};
        };
        const auto add_edge = [&](uint64_t page) {
            add(page, page_, physical_permissions(regions_, page), physical_permissions(updated, page));
        };
        const auto first = address & ~uint64_t(page_ - 1);
        const auto last = end & ~uint64_t(page_ - 1);
        const auto aligned_begin = first == address ? first : first + page_;
        if (address != first) add_edge(first);
        if (last > aligned_begin) add(aligned_begin, last - aligned_begin, old.permission & 3, permission & 3);
        if (end != last && (last != first || address == first)) add_edge(last);

        for (size_t step = 0; step < count; ++step) {
            const auto &change = changes[step];
            if (apply(change.address, change.size, change.after)) continue;
            while (step) {
                const auto &rollback = changes[--step];
                if (!apply(rollback.address, rollback.size, rollback.before))
                    throw std::runtime_error("Could not restore guest page protections");
            }
            return false;
        }
    }
    regions_.swap(updated);
    publish_snapshot_locked();
    return true;
}

void GuestArena::map_image(uint64_t address, size_t size, const std::filesystem::path &path) {
    map_image(address, size, path, 0, 0);
}

void GuestArena::map_image(uint64_t address, size_t size, const std::filesystem::path &path,
                           uint64_t ro_offset, uint64_t data_offset) {
    std::unique_lock lock(mutex_);
    const bool split_segments =
        ro_offset > 0 && ro_offset <= data_offset && data_offset <= size &&
        (ro_offset % 0x1000) == 0 && (data_offset % 0x1000) == 0;
    regions_.reserve(regions_.size() + (split_segments ? 3 : 1));
    const auto next = validate(address, size);
#ifdef _WIN32
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (file.tellg() != static_cast<std::streamoff>(size))
        throw std::runtime_error("Unexpected linked AOT image size");
    file.seekg(0);
    if (!VirtualAlloc(memory_ + address, size, MEM_COMMIT, PAGE_READWRITE))
        throw std::runtime_error("Could not commit linked AOT image pages");
    if (!file.read(reinterpret_cast<char *>(memory_ + address), size)) {
        VirtualFree(memory_ + address, size, MEM_DECOMMIT);
        throw std::runtime_error("Could not read the linked AOT image");
    }
#else
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) throw std::runtime_error("Could not open the linked AOT image");
    struct stat info{};
    const bool sized = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
                       info.st_size == static_cast<off_t>(size);
    int backing_fd = -1;
    void *base = MAP_FAILED;
#if defined(__linux__) && defined(MFD_CLOEXEC)
    if (sized && split_segments) {
        // Back segmented module images with an anonymous shared memfd so
        // svcMapProcessMemory (used by exlaunch/code mods) can create a true
        // shared-page RW alias while keeping guest code/rodata permissions accurate.
        const int mfd = memfd_create("inkypaint-nso", MFD_CLOEXEC);
        if (mfd >= 0) {
            if (ftruncate(mfd, static_cast<off_t>(size)) == 0) {
                void *src_view = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
                void *dst_view = mmap(memory_ + address, size, PROT_READ | PROT_WRITE,
                                      MAP_FIXED | MAP_SHARED, mfd, 0);
                if (src_view != MAP_FAILED && dst_view != MAP_FAILED) {
                    std::memcpy(dst_view, src_view, size);
                    munmap(src_view, size);
                    base = dst_view;
                    backing_fd = mfd;
                } else {
                    if (src_view != MAP_FAILED) munmap(src_view, size);
                    ::close(mfd);
                }
            } else {
                ::close(mfd);
            }
        }
    }
#endif
    if (base == MAP_FAILED) {
        // Replace only the reserved subrange we own. Modifications stay private.
        base = sized ? mmap(memory_ + address, size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE, fd, 0)
                     : MAP_FAILED;
    }
    close(fd);
    if (base == MAP_FAILED) throw std::runtime_error("Could not map the linked AOT image");
    if (backing_fd >= 0) {
        image_backings_.push_back({address, size, backing_fd});
    }
#endif
    if (split_segments) {
        std::vector<Region> segs;
        segs.push_back(Region{address, ro_offset, State::Code, 5, 0});
        if (data_offset > ro_offset)
            segs.push_back(Region{address + ro_offset, data_offset - ro_offset, State::Code, 1, 0});
        if (size > data_offset)
            segs.push_back(Region{address + data_offset, size - data_offset, State::CodeData, 3, 0});
        regions_.insert(next, segs.begin(), segs.end());
    } else {
        regions_.insert(next, Region{address, size, State::CodeData});
    }
    publish_snapshot_locked();
}

GuestArena::Region GuestArena::query(uint64_t address) const {
    const Snapshot *snap = snapshot_.load(std::memory_order_acquire);
    struct TlsEntry {
        const GuestArena *arena = nullptr;
        const Snapshot *snap = nullptr;
        uint64_t start = 0;
        uint64_t end = 0;
        Region region{};
    };
    thread_local TlsEntry tls_hot{};
    if (tls_hot.arena == this && tls_hot.snap == snap &&
        address >= tls_hot.start && address < tls_hot.end) [[likely]] {
        return tls_hot.region;
    }
    thread_local std::array<TlsEntry, 4> tls_cache{};
    thread_local uint32_t tls_next = 0;
    for (const auto &e : tls_cache) {
        if (e.arena == this && e.snap == snap && address >= e.start && address < e.end) {
            tls_hot = e;
            return e.region;
        }
    }
    const Region r = query_snapshot(*snap, address);
    if (r.size > 0 && r.address <= UINT64_MAX - r.size) {
        const TlsEntry entry{this, snap, r.address, r.address + r.size, r};
        tls_hot = entry;
        tls_cache[tls_next++ & 3u] = entry;
    }
    return r;
}

GuestArena::Region GuestArena::query_snapshot(const Snapshot &snap, uint64_t address) const {
    if (address >= size_) return {static_cast<uint64_t>(size_), uint64_t(0) - size_, State::Free};
    const auto &regions = snap.regions;
    const auto next = std::upper_bound(regions.begin(), regions.end(), address,
        [](uint64_t target, const Region &region) { return target < region.address; });
    const auto preceding = next == regions.begin() ? nullptr : &*(next - 1);
    const uint64_t start = preceding ? preceding->address + preceding->size : 0;
    const uint64_t end = next == regions.end() ? size_ : next->address;
    if (address >= start) return {start, end - start, State::Free};

    Region result = *preceding;
    uint64_t lower = result.address, upper = result.address + result.size;
    for (const auto &mapping : snap.stack_mappings) {
        const auto source_end = mapping.source + mapping.size;
        if (source_end <= address) lower = std::max(lower, source_end);
        else if (mapping.source > address) upper = std::min(upper, mapping.source);
        else {
            lower = std::max(lower, mapping.source);
            upper = std::min(upper, source_end);
            result.attribute |= 1;
            result.permission = 0;
            break;
        }
    }
    result.address = lower;
    result.size = upper - lower;
    return result;
}

GuestArena::Region GuestArena::query_locked(uint64_t address) const {
    if (address >= size_) return {static_cast<uint64_t>(size_), uint64_t(0) - size_, State::Free};
    const auto next = std::upper_bound(regions_.begin(), regions_.end(), address,
        [](uint64_t target, const Region &region) { return target < region.address; });
    const auto preceding = next == regions_.begin() ? nullptr : &*(next - 1);
    const uint64_t start = preceding ? preceding->address + preceding->size : 0;
    const uint64_t end = next == regions_.end() ? size_ : next->address;
    if (address >= start) return {start, end - start, State::Free};

    Region result = *preceding;
    uint64_t lower = result.address, upper = result.address + result.size;
    for (const auto &mapping : stack_mappings_) {
        const auto source_end = mapping.source + mapping.size;
        if (source_end <= address) lower = std::max(lower, source_end);
        else if (mapping.source > address) upper = std::min(upper, mapping.source);
        else {
            lower = std::max(lower, mapping.source);
            upper = std::min(upper, source_end);
            result.attribute |= 1;
            result.permission = 0;
            break;
        }
    }
    result.address = lower;
    result.size = upper - lower;
    return result;
}

std::span<const uint8_t> GuestArena::readable_prefix(uint64_t address, size_t limit) const {
    if (!limit) return {};
    const auto first = query(address);
    if (first.state == State::Free || !(first.permission & 1)) return {};
    uint64_t avail = std::min<uint64_t>(limit, first.size - (address - first.address));
    while (avail < limit) {
        const auto next = query(address + avail);
        if (next.state == State::Free || !(next.permission & 1) || next.size == 0) break;
        const uint64_t step = std::min<uint64_t>(limit - avail, next.size - ((address + avail) - next.address));
        if (!step) break;
        avail += step;
    }
    return {memory_ + address, static_cast<size_t>(avail)};
}

std::span<uint8_t> GuestArena::writable(uint64_t address, size_t size) const {
    const auto region = query(address);
    if (region.state == State::Free || !(region.permission & 2) || size > region.size - (address - region.address)) return {};
    return {memory_ + address, size};
}

bool GuestArena::collect_dirty_pages(uint64_t address, size_t size, std::vector<uint64_t> &out_pages, bool reset) const {
    out_pages.clear();
#ifdef _WIN32
    if (!write_watch_ || !memory_ || !size || address >= size_ || size > size_ - address) return false;
    const DWORD flags = reset ? WRITE_WATCH_FLAG_RESET : 0;
    const uintptr_t base_ptr = reinterpret_cast<uintptr_t>(memory_);
    constexpr ULONG_PTR kBatch = 4096;
    std::array<void *, kBatch> batch{};
    for (;;) {
        ULONG_PTR count = kBatch;
        DWORD gran = 0;
        if (GetWriteWatch(flags, memory_ + address, size, batch.data(), &count, &gran) != 0) {
            out_pages.clear();
            return false;
        }
        if (count == 0) break;
        out_pages.reserve(out_pages.size() + static_cast<size_t>(count));
        for (ULONG_PTR i = 0; i < count; ++i) {
            const uintptr_t p = reinterpret_cast<uintptr_t>(batch[i]);
            if (p >= base_ptr) {
                const uint64_t guest_off = static_cast<uint64_t>(p - base_ptr);
                if (guest_off >= address && guest_off < address + size)
                    out_pages.push_back(guest_off);
            }
        }
        if (count < kBatch || !reset) break;
    }
    return true;
#else
    (void)address;
    (void)size;
    (void)reset;
    return false;
#endif
}
} // namespace pc_aot
