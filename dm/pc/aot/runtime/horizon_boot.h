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

#include <array>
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
    uint64_t alias_mapped_bytes = 0;
    uint64_t user_exception_ctx_addr = 0;
    uint32_t operation_mode = 1;
    int32_t focus_mode = -1;
    bool performance_boost = false;
    std::string display_version = "1.0.0";
    std::atomic_bool launch_parameter_popped{false};
    struct GraphicsPool { uint64_t address, size; };
    std::optional<GraphicsPool> graphics_pool;
    SamplerDescriptors sampler_descriptors;
    TextureDescriptors texture_descriptors;
    struct DirtyPoolSlot { uint64_t pool; uint32_t index; };
    std::vector<DirtyPoolSlot> dirty_sampler_slots;
    std::vector<DirtyPoolSlot> dirty_texture_slots;
    uint64_t sampler_pool_reset_gen = 1;
    uint64_t texture_pool_reset_gen = 1;
    uint64_t sampler_pool_dirty_gen = 1;
    uint64_t texture_pool_dirty_gen = 1;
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
        // Who the player is now: what the launcher handed over, or a plugin's answer when one provides online play.
        bool ready() const;
        uint64_t current_id() const;
        std::string current_token() const;
    };
    Grid0Account grid0_account;

    uint32_t nvn_api_major = 55;
    uint32_t nvn_api_minor = 15;
    std::atomic_uint32_t nvn_depth_mode{0}; // NVN_DEPTH_MODE_NEAR_IS_MINUS_W default
    std::unordered_map<std::string, uint32_t> fragment_zero_w;
    // Aspect ratio mode: 0 = 16:9 letterbox/pillarbox, 1 = Dynamic (native-aspect render, UI kept 16:9), 2 = Stretch.
    std::atomic_uint32_t aspect_mode{1};
    std::atomic<float> window_aspect{16.0f / 9.0f};
    std::atomic<float> render_aspect{16.0f / 9.0f};
    uint32_t backing_render_w = 1920;
    uint32_t backing_render_h = 1080;
    std::atomic_uint64_t live_render_extent{(1920ull << 32) | 1080ull};
    uint64_t game_framework_bss = 0;
    uint64_t gfxmgr_instance_bss = 0;
    std::atomic_uint64_t display_buffer_addr{0};
    bool has_dynamic_backing() const {
        return display_buffer_addr.load(std::memory_order_acquire) != 0;
    }
    void sync_dynamic_resolution();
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
    struct LocalSession {
        uint32_t server_handle = 0;
        uint32_t client_handle = 0;
        bool server_closed = false;
        bool client_closed = false;
        bool request_pending = false;
        bool reply_pending = false;
        uint32_t reply_result = 0;
        std::array<uint8_t, 0x100> message{};
    };
    std::unordered_map<uint32_t, std::shared_ptr<LocalSession>> local_server_sessions;
    std::unordered_map<uint32_t, std::shared_ptr<LocalSession>> local_client_sessions;
    uint32_t next_local_session_handle = 0x150000;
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
void hid_poke_style();
GuestFn account_override(std::string_view name);
bool is_grid0_compatible_build(std::string_view main_build_id);
// The game's version by its main module, "" for a build nobody has looked at.
std::string splatoon3_version(std::string_view main_build_id);
bool init_grid0_account_from_stream(HorizonBoot &horizon, std::istream &input, bool compatible_build);
bool init_grid0_account_from_stdin(HorizonBoot &horizon, std::string_view main_build_id);
bool grid0_user_handle_ready(const HorizonBoot &horizon, uint64_t handle_guest_addr);
} // namespace pc_aot
