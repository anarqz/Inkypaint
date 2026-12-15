// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_memory.h"

#include <utility>
#include <vector>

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
    uint64_t submits;
    uint64_t last_fence;
    uint64_t total_cmd_bytes;
    uint64_t total_ctl_bytes;
    uint64_t total_compute_bytes;
};
static_assert(sizeof(Queue) == 56);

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
GuestFn nvn_program_override(std::string_view name);
GuestFn nvn_event_override(std::string_view name);
std::pair<uint32_t, uint32_t> nvn_texture_extent(const Ctx *context, uint64_t texture);
// Linearize an array of guest NVNcommandHandle pointers into a contiguous canonical record stream ending in OP_END.
size_t nvn_linearize_command_handles(Ctx *context, uint64_t handles_addr, int32_t count,
                                     std::vector<uint8_t> &out_stream, size_t &out_ctl_bytes,
                                     std::vector<uint64_t> *fenced_syncs = nullptr);
// Release acquired swapchain image and forward presentation to the active GPU backend.
void nvn_window_present(Ctx *context, uint64_t queue_addr, uint64_t window_addr, int32_t texture_index);
}
