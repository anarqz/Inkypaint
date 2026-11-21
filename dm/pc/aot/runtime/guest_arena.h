// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <filesystem>
#include <shared_mutex>
#include <span>
#include <vector>

namespace pc_aot {

class GuestArena {
public:
    enum class State : uint32_t { Free = 0, CodeData = 4, Normal = 5, Stack = 11, ThreadLocal = 12 };
    struct Region {
        uint64_t address, size;
        State state;
        uint32_t permission = 3, attribute = 0;
    };

    explicit GuestArena(size_t size);
    ~GuestArena();
    GuestArena(const GuestArena &) = delete;
    GuestArena &operator=(const GuestArena &) = delete;

    std::span<uint8_t> bytes() const { return {memory_, size_}; }
    void commit(uint64_t address, size_t size, State state);
    void resize_heap(uint64_t address, size_t current, size_t size);
    bool map_stack(uint64_t destination, uint64_t source, size_t size);
    bool unmap_stack(uint64_t destination, uint64_t source, size_t size);
    bool protect(uint64_t address, size_t size, uint32_t permission);
    bool set_attribute(uint64_t address, size_t size, uint32_t mask, uint32_t value);
    void map_image(uint64_t address, size_t size, const std::filesystem::path &path);
    Region query(uint64_t address) const;
    std::span<const uint8_t> readable_prefix(uint64_t address, size_t limit) const;
    std::span<uint8_t> writable(uint64_t address, size_t size) const;

private:
    Region query_locked(uint64_t address) const;
    void commit_locked(uint64_t address, size_t size, State state);
    bool update_mapping(Region old, uint64_t address, size_t size, uint32_t permission, uint32_t attribute);
    bool mapped_range(Region region, uint64_t address, size_t size) const;
    std::vector<Region>::iterator validate(uint64_t address, size_t size);
    size_t rounded(size_t size) const;

    struct StackMapping { uint64_t destination, source, size; };

    uint8_t *memory_;
    size_t size_;
    size_t page_;
    mutable std::shared_mutex mutex_;
    std::vector<Region> regions_;
    std::vector<StackMapping> stack_mappings_;
};

} // namespace pc_aot
