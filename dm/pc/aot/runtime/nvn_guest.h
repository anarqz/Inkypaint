// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_memory.h"

#include <utility>

namespace pc_aot::nvn_guest {
struct Device {
    uint32_t magic, flags, origin, depth_mode;
    uint64_t debug_callback, debug_data;
};
static_assert(sizeof(Device) == 32);

inline constexpr uint32_t QueueMagic = 0x55455551;
inline constexpr uint32_t SyncMagic = 0x434e5953;
struct Sync {
    uint32_t magic, fenced;
    uint64_t fence;
};
static_assert(sizeof(Sync) == 16);

struct Queue {
    uint32_t magic, origin;
    uint64_t device;
};
static_assert(sizeof(Queue) == 16);

inline constexpr uint32_t PoolMagic = 0x4c4f4f50;
inline constexpr uint32_t CpuNoAccess = 0x1;

struct Pool {
    uint32_t magic, flags;
    uint64_t storage, size;
};
static_assert(sizeof(Pool) == 24);

struct DescriptorPool {
    uint64_t pool, offset;
    uint32_t count, padding;
};
static_assert(sizeof(DescriptorPool) == 24);
} // namespace pc_aot::nvn_guest

namespace pc_aot {
GuestFn nvn_queue_override(std::string_view name);
GuestFn nvn_texture_override(std::string_view name);
GuestFn nvn_buffer_override(std::string_view name);
GuestFn nvn_command_override(std::string_view name);
GuestFn nvn_pipeline_override(std::string_view name);
GuestFn nvn_vertex_override(std::string_view name);
GuestFn nvn_window_override(std::string_view name);
std::pair<uint32_t, uint32_t> nvn_texture_extent(const Ctx *context, uint64_t texture);
}
