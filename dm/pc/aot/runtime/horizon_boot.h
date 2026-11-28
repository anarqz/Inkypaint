// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "audio_service.h"
#include "guest_arena.h"
#include "guest_runtime.h"
#include "horizon_ipc.h"
#include "horizon_services.h"
#include "horizon_threads.h"
#include "nvn_backend.h"
#include "nvn_sampler.h"
#include "nvn_texture.h"
#include "nvn_virtual_memory.h"
#include "romfs_service.h"
#include "shared_font.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace pc_aot {
struct HorizonBoot {
    GuestArena &arena;
    RomFsService romfs;
    SharedFontService shared_fonts{arena};
    AudioService audio;
    HorizonIpc ipc;
    HorizonServices services;
    uint64_t app_pool = 0xcd500000;
    uint64_t initial_memory = 0x4000000;
    uint64_t system_resource = 0;
    uint64_t program_id = 0;
    uint64_t heap_size = 0;
    uint32_t operation_mode = 1;
    int32_t focus_mode = -1;
    bool performance_boost = false;
    std::string display_version = "1.0.0";
    std::atomic_bool launch_parameter_popped{false};
    struct GraphicsPool { uint64_t address, size; };
    std::optional<GraphicsPool> graphics_pool;
    SamplerDescriptors sampler_descriptors;
    TextureDescriptors texture_descriptors;
    std::atomic_uint64_t sampler_pool_gen{1};
    std::atomic_uint64_t texture_pool_gen{1};
    std::unordered_map<uint64_t, NvnProgramInfo> programs;
    std::atomic_uint64_t next_texture_serial{1};
    std::atomic_uint64_t next_program_serial{1};
    std::atomic_uint64_t next_fence_ticket{1};
    NvnGpuBackend *gpu_backend = nullptr;
    NvnVirtualMemory virtual_memory;
    std::atomic_uint32_t hid_styles{UINT32_MAX};
    std::atomic_int64_t hid_sampling{1 << 16};
    std::atomic_uint64_t hid_buttons{0};
    std::atomic_int32_t hid_lx{0}, hid_ly{0}, hid_rx{0}, hid_ry{0};
    uint64_t next_account_token = 0x5553455200000000;
    std::unordered_set<uint64_t> open_account_sessions;

    struct Grid0Account {
        uint64_t id = 0;
        int64_t expiry = 0;
        std::string token;
        bool online = false;
        bool ready() const;
    };
    Grid0Account grid0_account;

    uint32_t nvn_api_major = 55;
    uint32_t nvn_api_minor = 15;
    std::atomic_uint32_t nvn_depth_mode{0}; // NVN_DEPTH_MODE_NEAR_IS_MINUS_W default
    uint64_t cmd_overflow_cursor = 0;
    uint64_t cmd_overflow_committed = 0;

    bool operation_notifications = false;
    bool performance_notifications = false;

    struct TransferMemory { uint64_t address, size; uint32_t owner_permission; };
    std::unordered_map<uint32_t, TransferMemory> transfer_memory;
    uint32_t next_transfer_handle = 0x2000;

    // Vsync is paced by a monotonic clock until presentation owns it.
    using VsyncClock = std::chrono::steady_clock;
    std::unordered_map<uint32_t, VsyncClock::time_point> vsync_events;
    uint32_t next_vsync_handle = 0xe0000;
    struct GenericEvent { bool signaled = false; bool auto_clear = false; };
    std::unordered_map<uint32_t, std::shared_ptr<GenericEvent>> generic_events;
    uint32_t next_event_handle = 0x110000;
    std::condition_variable event_cv;
    uint64_t attach_readable_event = 0;
    uint32_t create_vsync_event();
    uint32_t create_event(bool initially_signaled, bool auto_clear);
    void signal_event(uint32_t handle);

    void set_nvn_api(std::string_view value);
    void read_profile(const std::filesystem::path &path, std::string_view main_build_id);

    std::mutex mutex;
    HorizonThreads threads{arena, &event_cv};

    // Ctx::rt points to the boot services for this guest.
    static void service(Ctx *ctx, uint32_t immediate);
    static void yield(Ctx *ctx);
};
GuestFn hid_override(std::string_view name);
GuestFn account_override(std::string_view name);
bool is_grid0_compatible_build(std::string_view main_build_id);
bool init_grid0_account_from_stream(HorizonBoot &horizon, std::istream &input, bool compatible_build);
bool init_grid0_account_from_stdin(HorizonBoot &horizon, std::string_view main_build_id);
bool grid0_user_handle_ready(const HorizonBoot &horizon, uint64_t handle_guest_addr);
} // namespace pc_aot
