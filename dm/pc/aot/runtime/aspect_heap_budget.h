// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace pc_aot {

inline constexpr uint64_t AspectHeapHeadroom = 256ull * 1024 * 1024;

struct AspectHeapBudget {
    uint32_t graphics_kib;
    uint32_t textures_kib;
};

// Resize the two positive budgets in the loaded little-endian HeapDef BYML.
// Both entries must be valid before either one is updated.
inline AspectHeapBudget widen_aspect_heaps(std::span<uint8_t> bytes, uint32_t width, uint32_t height) {
    if (bytes.size() < 16 || bytes[0] != 'Y' || bytes[1] != 'B') return {};
    const auto read_u32 = [&](size_t pos) {
        uint32_t value = 0;
        if (pos <= bytes.size() && bytes.size() - pos >= sizeof value)
            std::memcpy(&value, bytes.data() + pos, sizeof value);
        return value;
    };
    const size_t keys = read_u32(4);
    if (keys > bytes.size() - 4 || bytes[keys] != 0xc2) return {};
    const uint32_t key_count = read_u32(keys) >> 8;
    if (key_count > (bytes.size() - keys - 4) / 4) return {};

    // Return the offset of the inline value for the requested dictionary entry.
    const auto find = [&](size_t dict, std::string_view key, uint8_t value_type) -> size_t {
        if (dict > bytes.size() - 4 || bytes[dict] != 0xc1) return 0;
        const uint32_t count = read_u32(dict) >> 8;
        if (count > (bytes.size() - dict - 4) / 8) return 0;
        for (size_t entry = dict + 4, end = entry + 8ull * count; entry < end; entry += 8) {
            const uint32_t tag = read_u32(entry);
            const uint32_t index = tag & 0xffffff;
            if (index >= key_count || (tag >> 24) != value_type) continue;
            const size_t offset = read_u32(keys + 4 + 4ull * index);
            if (offset >= bytes.size() - keys || key.size() >= bytes.size() - keys - offset) continue;
            const auto *name = bytes.data() + keys + offset;
            if (std::memcmp(name, key.data(), key.size()) == 0 && name[key.size()] == 0) return entry + 4;
        }
        return 0;
    };
    const size_t heaps_entry = find(read_u32(12), "Heaps", 0xc1);
    if (!heaps_entry) return {};
    const size_t heaps = read_u32(heaps_entry);
    const size_t graphics_entry = find(heaps, "Graphics", 0xc1);
    const size_t textures_entry = find(heaps, "DynamicTextureAllocatorMem", 0xc1);
    if (!graphics_entry || !textures_entry) return {};
    const size_t graphics_size = find(read_u32(graphics_entry), "Size", 0xd1);
    const size_t textures_size = find(read_u32(textures_entry), "Size", 0xd1);
    if (!graphics_size || !textures_size || graphics_size == textures_size) return {};
    const uint32_t graphics = read_u32(graphics_size);
    const uint32_t textures = read_u32(textures_size);
    if (!textures || textures > graphics || graphics > (1u << 20)) return {};

    constexpr uint64_t base_pixels = 1920ull * 1080;
    const uint64_t pixels = uint64_t(width) * height;
    if (pixels <= base_pixels || pixels > 2 * base_pixels) return {};
    const auto scale = [&](uint32_t kib) { return (kib * pixels + base_pixels - 1) / base_pixels; };
    const auto enlarged_graphics = static_cast<uint32_t>(scale(graphics));
    const auto enlarged_textures = static_cast<uint32_t>(scale(textures));
    if (enlarged_graphics - graphics > AspectHeapHeadroom / 1024u) return {};
    std::memcpy(bytes.data() + graphics_size, &enlarged_graphics, sizeof enlarged_graphics);
    std::memcpy(bytes.data() + textures_size, &enlarged_textures, sizeof enlarged_textures);
    return {enlarged_graphics, enlarged_textures};
}
} // namespace pc_aot
