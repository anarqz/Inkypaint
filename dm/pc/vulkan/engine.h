// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "format.h"
#include "game_overlay.h"
#include "dmsh_abi.h"
#include "horizon_boot.h"
#include "nvn_backend.h"
#include "perf_overlay.h"
#include "pipeline_state.h"
#include "replay.h"
#include "sampler.h"
#include "shader_lib.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <vulkan/vulkan.h>

#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
#include "mac_window.h"
#include <memory>
#else
struct GLFWwindow;
#endif
#endif

namespace nvk {

// The last NVN records the replay reached on this thread (oldest first, at most `cap`), for the
// Windows crash handler in dm/pc/aot/runtime/run_module.cpp. trace_replay_op records one record.
void trace_replay_op(uint32_t op, uint32_t size);
size_t last_replay_ops(uint32_t *ops, uint32_t *sizes, size_t cap);

struct EngineConfig {
    std::filesystem::path shader_dir;
    std::filesystem::path pipeline_cache_path;
    bool windowed = false;
    bool fullscreen = false;
    bool async_pipelines = false;
    bool perf_overlay = false;
    bool vsync = true;
    bool present_linear = true;
    bool shadows = true;
    float anisotropy_override = 0.0f; // 0 = game default, 1..16 = override
    float texture_lod_bias = 0.0f;
    uint32_t aspect_mode = 1; // 0 = 16:9 letterbox, 1 = Dynamic (match window, 16:9 UI), 2 = Stretch
    uint32_t window_width = 1280;
    uint32_t window_height = 720;
    uint32_t target_fps = 60;
    uint32_t prewarm_frames = 0;
    std::function<void(bool)> prewarm_complete;
    std::string window_title = "Inkypaint";
    std::filesystem::path window_icon_path;
};

struct EngineStats {
    uint64_t submissions = 0;
    uint64_t presents = 0;
    uint64_t draws = 0;
    uint64_t dispatches = 0;
    uint64_t pipelines_compiled = 0;
    uint64_t pipeline_feedback = 0;
    uint64_t pipeline_cache_hits = 0;
    double pipeline_create_ms = 0.0;
    uint64_t async_cache_ready = 0;
    uint64_t async_pipeline_jobs = 0;
    double async_pipeline_wait_ms = 0.0;
    uint64_t descriptor_cache_hits = 0;
    uint64_t descriptor_sets_written = 0;
    // Draws skipped because their pipeline was still compiling (see async_pipeline_wait_ms_).
    uint64_t async_pipeline_skips = 0;
    // Every other reason a draw can be dropped, counted so a missing model is never silent.
    uint64_t skip_program = 0;   // no translated SPIR-V for the program or a declared stage
    uint64_t skip_async = 0;     // pipeline still compiling and this pass may skip
    uint64_t skip_shadow = 0;    // shadows=0 depth-only pass
    uint64_t skip_env = 0;       // DM_PC_NO_MIP_RT / DM_PC_SKIP_PROGRAM
    uint64_t tex_misses = 0;     // texture bindings that fell back to the zero texture
    // Texture/sampler descriptor slots resolved from the guest pools instead of the cache. A healthy
    // frame resolves a few dozen; a figure near draws*bindings means pool churn is defeating it.
    uint64_t tex_slow_resolves = 0;
    uint64_t samp_slow_resolves = 0;
    uint64_t tex_pool_switches = 0;
    uint64_t tex_pool_syncs = 0;
    uint64_t samp_pool_syncs = 0;
    uint64_t feedback_copies = 0;
    double last_frame_ms = 0.0;
};

// High-performance Vulkan 1.1+ NVN execution engine implementing pc_aot::NvnGpuBackend.
// Features:
//  - 3-frames-in-flight command/fence/descriptor/staging ring (no per-frame vkQueueWaitIdle)
//  - Persistent-mapped NVN memory pool backing with O(log N) guest GPU address lookup
//  - Cached VkImage/VkImageView/VkSampler/VkRenderPass/VkFramebuffer/VkPipeline objects
//  - Per-frame hashed descriptor-set reuse & persistent on-disk VkPipelineCache
//  - Lock-step 60 fps frame pacing, GLFW swapchain presentation, and live HID polling
class VulkanNvnEngine final : public pc_aot::NvnGpuBackend {
public:
    bool pipeline_cache_loaded() const { return shader_lib_.pipeline_cache_loaded(); }
    bool has_screen_ui_shaders() const { return !screen_ui_shaders_.empty(); }
    static constexpr uint32_t FramesInFlight = 8;
    static constexpr uint32_t MaxSubmitParts = 12;
    static constexpr uint32_t OccQueriesPerSlot = 4096;
    static constexpr VkDeviceSize StagingRingBytes = 16 * 1024 * 1024; // 16 MiB per frame slot (+ dynamic overflow)

    VulkanNvnEngine(pc_aot::HorizonBoot &horizon, EngineConfig config = {});
    ~VulkanNvnEngine() override;

    VulkanNvnEngine(const VulkanNvnEngine &) = delete;
    VulkanNvnEngine &operator=(const VulkanNvnEngine &) = delete;

    // Register a SPIR-V shader module directly (useful for tests & built-in shaders).
    bool register_shader_spirv(const std::string &hex_key, VkShaderStageFlagBits stage,
                               std::span<const uint32_t> words,
                               std::string_view res_json = {},
                               std::span<const uint8_t> c1_bytes = {});

    // NvnGpuBackend overrides
    void on_memory_pool_init(uint64_t pool_guest_addr, uint64_t storage_addr,
                             uint64_t size, uint32_t flags) override;
    void on_memory_pool_finalize(uint64_t pool_guest_addr) override;
    void on_memory_pool_flush(uint64_t storage_addr, uint64_t size) override;
    void on_memory_pool_invalidate(uint64_t storage_addr, uint64_t size) override;
    void on_texture_write_texels(uint64_t texture_address) override;
    void on_texture_read_texels(const pc_aot::NvnTexture &texture, uint32_t level,
                                uint32_t base_layer, uint32_t layer_count) override;
    void on_program_set_shaders(const pc_aot::NvnProgramInfo &program) override;
    void on_program_finalize(uint64_t serial) override;
    uint64_t submit_commands(uint64_t queue_addr, uint32_t origin_mode,
                             std::span<const uint8_t> stream) override;
    uint64_t submit_owned_commands(uint64_t queue_addr, uint32_t origin_mode,
                                   std::vector<uint8_t> &stream) override;
    void flush_queue(uint64_t queue_addr) override;
    void finish_queue(uint64_t queue_addr) override;
    void poll_host_events() override;
    void pump_window_events() override;
    uint32_t wait_fence(uint64_t fence_ticket, uint64_t timeout_ns) override;
    void present_texture(uint64_t queue_addr, uint64_t window_addr,
                         const pc_aot::NvnTexture &texture, int32_t interval,
                         const NVNrectangle &crop) override;
    bool poll_input(pc_aot::NpadLiveState &out) override;

    // Inspection & readback helpers for tests and diagnostics
    bool window_should_close() const;
    EngineStats stats() const;
    std::string device_name() const { return device_name_; }
    bool readback_last_frame(std::vector<uint8_t> &rgba_out, uint32_t &w_out, uint32_t &h_out) const;

private:
    void init_gpu_markers();
    void gpu_marker(VkCommandBuffer cmd, const char *op);
    void report_gpu_markers();
    void make_rt_substitute(VkCommandBuffer cmd);
    uint64_t rt_sub_addr = 0;

    struct BufferAlloc {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void *mapped = nullptr;
        VkDeviceSize size = 0;
        bool host_imported = false;
    };

    struct PoolEntry {
        uint32_t owner_count = 1;
        uint64_t storage_addr = 0;
        uint64_t size = 0;
        uint32_t flags = 0;
        uint64_t last_sync_epoch = 0;
        bool uses_explicit_flush = false;
        bool host_imported = false;
        bool device_local = false;
        bool counted_non_imported = false;
        bool mirror_wanted = false;
        bool mirror_ineligible = false;
        BufferAlloc gpu;
        BufferAlloc mirror;
        std::vector<std::pair<uint64_t, uint64_t>> mirror_dirty_ranges;
    };

    struct FrameSlot {
        VkCommandPool cmd_pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        std::array<VkCommandBuffer, MaxSubmitParts> part_cmds{};
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquire_sem = VK_NULL_HANDLE;
        VkQueryPool occ_pool = VK_NULL_HANDLE;
        VkQueryPool ts_pool = VK_NULL_HANDLE;
        uint32_t ts_parts = 0;
        uint32_t occ_next = 0;
        uint32_t occ_used = 0;
        struct PendingOccReport {
            enum class Kind : uint8_t { Report = 0, Fold = 1, Zero = 2 };
            Kind kind = Kind::Report;
            uint64_t addr = 0;
            uint64_t timestamp = 0;
            std::vector<uint32_t> queries;
        };
        std::vector<PendingOccReport> occ_reports;
        VkDescriptorPool desc_pool = VK_NULL_HANDLE;
        std::vector<VkDescriptorPool> overflow_desc_pools;
        BufferAlloc staging;
        VkDeviceSize staging_cursor = 0;
        std::vector<BufferAlloc> overflow_staging;
        VkDeviceSize overflow_staging_cursor = 0;
        uint64_t fence_ticket = 0;
        // Breadcrumb for hang diagnosis: what this slot's last submission was doing.
        uint64_t crumb_epoch = 0;
        uint32_t crumb_parts = 0;
        uint32_t crumb_draws = 0;
        uint32_t crumb_dispatches = 0;
        std::string crumb_vs, crumb_fs, crumb_cs;
        struct LinearReadback {
            const uint8_t *pixels;
            uint64_t address;
            size_t pitch, row_bytes;
            uint32_t rows;
            uint32_t fill_value = 0; // Used for a GPU buffer clear when pixels is null.
        };
        std::vector<LinearReadback> linear_readbacks;
        struct HostEventSignal {
            uint64_t address;
            uint32_t mode, value;
        };
        std::vector<HostEventSignal> host_events;
        struct DescCacheEntry {
            uint64_t key_lo = 0;
            uint64_t key_hi = 0;
            VkDescriptorSet set = VK_NULL_HANDLE;
            uint32_t gen = 0;
        };
        std::vector<DescCacheEntry> desc_cache;
        uint32_t desc_cache_gen = 1;
        uint32_t desc_cache_count = 0;
        uint64_t desc_resource_epoch = 0;
        bool used_overflow_staging = false;
        std::unordered_map<VkDescriptorSetLayout, std::vector<VkDescriptorSet>> free_desc_sets;
        uint32_t fence_waiters = 0;
        VkBuffer support_buf = VK_NULL_HANDLE;
        VkDeviceSize support_off = 0;
        std::array<float, 4> support_viewport{};
        struct CachedDrvBuf {
            VkBuffer buf = VK_NULL_HANDLE;
            VkDeviceSize off = 0;
            uint64_t gen = 0;
        };
        std::array<CachedDrvBuf, 6> cached_c0{};
        std::array<CachedDrvBuf, 6> cached_c2{};
        std::array<CachedDrvBuf, 6> cached_cbsize{};
        using CbufSizes = std::array<uint32_t, ((DMSH_CBSIZE_SLOTS + 3) / 4) * 4>;
        std::map<CbufSizes, CachedDrvBuf> cbsize_tables;
    };

    struct TextureKey {
        uint64_t address = 0;
        uint32_t width = 0, height = 0, depth = 0;
        uint32_t levels = 1, format = 0, target = 0, samples = 0;
        uint32_t stride = 0, layout_flags = 0;
        uint16_t packaged_layout = 0, gob_order = 0;

        explicit TextureKey(const pc_aot::NvnTexture &tex);
        bool operator==(const TextureKey &) const noexcept = default;
    };
    struct TextureKeyHash {
        size_t operator()(const TextureKey &k) const noexcept {
            uint64_t h = 14695981039346656037ull;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            mix(k.address);
            mix((uint64_t(k.width) << 32) | k.height);
            mix((uint64_t(k.depth) << 32) | k.levels);
            mix((uint64_t(k.format) << 32) | k.target);
            mix((uint64_t(k.samples) << 32) | k.stride);
            mix((uint64_t(k.layout_flags) << 32) | (uint64_t(k.packaged_layout) << 16) | k.gob_order);
            return static_cast<size_t>(h);
        }
    };

    struct SubViewKey {
        uint32_t base_level = 0, level_count = 1, base_layer = 0, layer_count = 1;
        VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_2D;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        uint16_t swizzle = 0; // packed 4x3-bit NVN swizzle | (noalpha << 12)
        bool block_attachment = false;
        bool operator==(const SubViewKey &) const noexcept = default;
    };
    struct SubViewKeyHash {
        size_t operator()(const SubViewKey &k) const noexcept {
            uint64_t h = 14695981039346656037ull;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            mix((uint64_t(k.base_level) << 32) | k.level_count);
            mix((uint64_t(k.base_layer) << 32) | k.layer_count);
            mix((uint64_t(k.view_type) << 32) | static_cast<uint32_t>(k.format));
            mix((uint64_t(k.aspect) << 16) | k.swizzle);
            mix(k.block_attachment);
            return static_cast<size_t>(h);
        }
    };

    struct CachedTexture {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceSize allocation_bytes = 0;
        // Suballocation in a shared texture memory block (RADV), released by destroy_texture.
        // block_id 0 means the image owns `memory` (or has none).
        uint32_t block_id = 0;
        VkDeviceSize block_offset = 0;
        VkDeviceSize block_size = 0;
        std::unordered_map<SubViewKey, VkImageView, SubViewKeyHash> sub_views;
        VkFormat vk_format = VK_FORMAT_UNDEFINED;
        VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_2D;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        uint32_t width = 0, height = 0, depth = 1, levels = 1, layers = 1, samples = 1;
        uint32_t nvn_format = 0;
        uint16_t swizzle = 0;
        uint8_t stencil = 0;
        uint64_t guest_address = 0;
        uint64_t backing_address = 0;
        uint64_t layout_size = 0;
        uint32_t linear_pitch = 0;
        uint64_t linear_sync_epoch = 0;
        uint64_t linear_sync_checked_epoch = 0;
        // Submit whose resolve already tried to upload this texture from guest memory. A texture
        // whose upload keeps failing (an address the page table cannot resolve, a format that has
        // no exact mapping) would otherwise pay the pool lookup and guest-descriptor copy on every
        // binding of the submit; one attempt per submit is all a new write can change.
        uint64_t upload_retry_epoch = 0;
        // True while the image's contents came from guest memory (an upload). A render pass, a copy
        // into it or a compute write clears it: a CPU pool flush must then not replace what the GPU
        // wrote. Splatoon 3 paints its ink map on the GPU and reads it back for the player's swim
        // state; re-uploading stale guest bytes over it after a flush left the state wrong until the
        // player left the ink and came back.
        bool guest_sourced = false;
        uint32_t linear_sweep_cursor = 0;
        uint32_t linear_last_dirty_band = UINT32_MAX;
        uint64_t linear_last_dirty_epoch = 0;
        bool linear_ww_primed = false;
        std::vector<uint64_t> linear_band_hashes;
        uint64_t serial = 0;
        uint64_t write_epoch = 1;
        uint64_t shadow_map_frame = UINT64_MAX;
        uint64_t shadow_cleared_frame = UINT64_MAX;
        bool is_linear = false;
        bool used_as_rt = false;
        bool uploaded = false;
        bool in_cpu_upload_list = false;
        bool block_attachment = false;
        bool feedback_attachment = false;
        bool storage_capable = false;
    };

    struct TextureMemoryBlock {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint32_t memory_type = 0;
        uint32_t id = 0;
        uint32_t live = 0;
        // Free ranges (offset, size), sorted by offset and coalesced.
        std::vector<std::pair<VkDeviceSize, VkDeviceSize>> free;
    };
    static constexpr VkDeviceSize TextureMemoryBlockSize = 32ull << 20;
    std::vector<TextureMemoryBlock> texture_memory_blocks_;
    bool pool_texture_memory_ = false;
    uint32_t next_texture_block_id_ = 1;

    // A small stand-in render target for DM_PC_SUB_RT_TEX, held outside textures_.
    CachedTexture rt_substitute_{};
    bool rt_substitute_ready_ = false;

    struct FeedbackSnapshot {
        CachedTexture texture;
        uint64_t epoch = 0;
        uint64_t last_use_ticket = 0;
        std::array<uint64_t, 16> level_epochs{};
    };

    struct StagedBlockRtKey {
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0, height = 0, layers = 1, slot = 0;
        bool operator==(const StagedBlockRtKey &) const noexcept = default;
    };
    struct StagedBlockRtKeyHash {
        size_t operator()(const StagedBlockRtKey &k) const noexcept {
            uint64_t h = 14695981039346656037ull;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            mix(static_cast<uint32_t>(k.format));
            mix((uint64_t(k.width) << 32) | k.height);
            mix((uint64_t(k.layers) << 32) | k.slot);
            return static_cast<size_t>(h);
        }
    };
    struct ActiveStagedBlockRt {
        CachedTexture *dst = nullptr;
        CachedTexture *staging = nullptr;
        uint32_t level = 0;
        uint32_t base_layer = 0;
        uint32_t layer_count = 1;
        uint32_t mip_w = 0, mip_h = 0;
        uint32_t blk_w = 0, blk_h = 0;
        uint32_t block_bytes = 0;
        bool operator==(const ActiveStagedBlockRt &) const noexcept = default;
    };

    struct ClearPipeKey {
        uint64_t render_pass_hash = 0;
        uint32_t color_count = 0;
        uint32_t samples = 1;
        uint8_t has_depth = 0;
        uint8_t color_index = 0;
        uint8_t color_mask = 0;
        uint8_t write_depth = 0;
        uint8_t write_stencil = 0;
        bool operator==(const ClearPipeKey &) const noexcept = default;
    };
    struct ClearPipeKeyHash {
        size_t operator()(const ClearPipeKey &k) const noexcept {
            uint64_t h = 14695981039346656037ull;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            mix(k.render_pass_hash);
            mix((uint64_t(k.color_count) << 32) | k.samples);
            mix(uint64_t(k.has_depth) | (uint64_t(k.color_index) << 8) |
                (uint64_t(k.color_mask) << 16) | (uint64_t(k.write_depth) << 24) |
                (uint64_t(k.write_stencil) << 32));
            return static_cast<size_t>(h);
        }
    };

    struct CachedTexPoolEntry {
        uint32_t gen = 0;
        CachedTexture *ct = nullptr;
        view_t view{};
        VkImageView default_view = VK_NULL_HANDLE;
        VkImageViewType default_view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        uint16_t descriptor_swizzle = 0;
        uint8_t stencil = 0;
        bool valid = false;
    };

    struct CachedSampPoolEntry {
        uint32_t gen = 0;
        VkSampler sampler = VK_NULL_HANDLE;
        VkSampler sampler_3d = VK_NULL_HANDLE;
        float min_lod = 0.0f;
        float max_lod = 1000.0f;
        bool has_desc = false;
        bool is_compare = false;
    };

    // One resolution table per NVN texture descriptor pool. The game switches the bound pool
    // often (Splatoon 3 binds a different one per view/pass, over a hundred times a frame), so a
    // single table cleared on every switch re-resolved every bound texture from the guest
    // descriptors each pass. Keeping a table per pool address leaves the other pools' entries hot.
    struct TexPoolTable {
        uint64_t gen = 0;       // horizon_.texture_pool_gen this table has consumed
        uint64_t reset_gen = 0; // horizon_.texture_pool_reset_gen it has consumed
        uint32_t epoch = 1;     // CachedTexPoolEntry::gen stamp; ++ invalidates every entry
        uint64_t last_use = 0;
        std::vector<CachedTexPoolEntry> entries;
    };
    struct SampPoolTable {
        uint64_t gen = 0;
        uint64_t reset_gen = 0;
        uint32_t epoch = 1;
        uint64_t last_use = 0;
        std::vector<CachedSampPoolEntry> entries;
    };

    struct PreparedTexBinding {
        CachedTexture *ct = nullptr;
        view_t view{};
        VkImageView default_view = VK_NULL_HANDLE;
        VkImageViewType default_view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        uint16_t descriptor_swizzle = 0;
        uint8_t stencil = 0;
        uint32_t tex_id = 0;
        uint32_t samp_id = 0;
        bool valid = false;
    };

    struct RenderPassKey {
        uint32_t color_count = 0;
        std::array<VkFormat, 8> color_formats{};
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        uint32_t samples = 1;
        uint8_t depth_read_only = 0;
        uint8_t depth_clear_aspects = 0;
        uint8_t color_general_mask = 0;
        uint8_t color_feedback_mask = 0;
        bool depth_feedback = false;
        bool operator==(const RenderPassKey &) const noexcept = default;
    };
    struct RenderPassKeyHash {
        size_t operator()(const RenderPassKey &k) const noexcept {
            uint64_t h = 14695981039346656037ull;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            mix(k.color_count);
            for (auto f : k.color_formats) mix(static_cast<uint64_t>(f));
            mix(static_cast<uint64_t>(k.depth_format));
            mix(k.samples);
            mix((uint64_t(k.depth_clear_aspects) << 16) | (uint64_t(k.color_general_mask) << 8) | k.depth_read_only);
            mix((uint64_t(k.color_feedback_mask) << 8) | k.depth_feedback);
            return static_cast<size_t>(h);
        }
    };

    struct FramebufferKey {
        VkRenderPass pass = VK_NULL_HANDLE;
        uint32_t count = 0;
        std::array<VkImageView, 9> views{};
        uint32_t width = 0, height = 0, layers = 1;
        bool operator==(const FramebufferKey &) const noexcept = default;
    };
    struct FramebufferKeyHash {
        size_t operator()(const FramebufferKey &k) const noexcept {
            uint64_t h = 14695981039346656037ull;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            mix(reinterpret_cast<uintptr_t>(k.pass));
            mix(k.count);
            for (uint32_t i = 0; i < k.count && i < k.views.size(); ++i)
                mix(reinterpret_cast<uintptr_t>(k.views[i]));
            mix((uint64_t(k.width) << 32) | k.height);
            mix(k.layers);
            return static_cast<size_t>(h);
        }
    };

    struct BoundProgram {
        bool screen_ui = false;
        bool writes_storage = false;
        // Draws issued with and without colour attachments: a program that only ever draws into
        // depth is either a shadow/prepass program or a model whose colour draws are being dropped.
        uint64_t draws_color = 0;
        uint64_t draws_depth_only = 0;
        uint64_t tex_misses = 0;   // bindings of this program that fell back to the zero texture
        // False when the game declared a stage whose SPIR-V is not in the pack. Such a program is
        // incomplete: drawing it with the stages that did load renders the declaration's other
        // stages as undefined output, so the draw is skipped instead (see cb_prepare_draw).
        bool stages_complete = true;
        // Stages the program declares but the pack cannot translate (NVN stage bits).
        uint32_t missing_stages = 0;
        uint64_t serial = 0;
        const CompiledShader *vs = nullptr;
        const CompiledShader *fs = nullptr;
        const CompiledShader *gs = nullptr;
        const CompiledShader *tcs = nullptr;
        const CompiledShader *tes = nullptr;
        const CompiledShader *cs = nullptr;
        const ProgramLayout *gfx_layout = nullptr;
        const ProgramLayout *cs_layout = nullptr;
        VkShaderModule default_fs_module = VK_NULL_HANDLE;
        VkPipeline compute_pipeline = VK_NULL_HANDLE;
        struct FastPipeCache {
            VkShaderModule fs_mod = VK_NULL_HANDLE;
            VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
            uint64_t rp_hash = 0;
            VkPipelineCreateFlags fb_flags = 0;
            uint32_t prim = 0;
            uint32_t int_targets = 0;
            uint32_t dm1 = 0;
            uint32_t patch = 0;
            VkPipeline pipe = VK_NULL_HANDLE;
        } fast_pipe{};
    };

    struct BufferBinding {
        uint64_t addr = 0;
        uint64_t size = 0;
        VkBuffer cached_buf = VK_NULL_HANDLE;
        VkDeviceSize cached_off = 0;
        VkDeviceSize cached_avail = 0;
        uint64_t cached_epoch = 0;
    };

    void init_vulkan();
    void destroy_vulkan();
    void log_device_fault(const char *what);
#if defined(VK_EXT_DEVICE_FAULT_EXTENSION_NAME) && defined(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)
    void log_fault_bindings(const VkDeviceFaultAddressInfoEXT &fault);
    struct AddressBindingEvent {
        VkDeviceAddress base = 0;
        VkDeviceSize size = 0;
        uint64_t object = 0;
        VkObjectType type = VK_OBJECT_TYPE_UNKNOWN;
        VkDeviceAddressBindingTypeEXT operation = VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT;
    };
    VkDebugUtilsMessengerEXT address_binding_messenger_ = VK_NULL_HANDLE;
    std::mutex address_binding_mutex_;
    std::vector<AddressBindingEvent> address_binding_events_;
    size_t address_binding_count_ = 0;
#endif
    void vk_check_dev(VkResult res, const char *what);
    bool enter_pipeline_driver(std::unique_lock<std::mutex> &lock, VkPipelineCreateFlags flags);
    bool enqueue_pipeline_work(std::packaged_task<void()> work, bool high_priority = false);
    void record_pipeline_creation(std::chrono::steady_clock::duration elapsed, VkPipelineCreationFeedback feedback,
                                  bool cache_only = false);
    uint32_t find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags flags) const;
    struct MemoryBudget {
        std::array<VkDeviceSize, VK_MAX_MEMORY_HEAPS> budget{}, usage{};
    };
    MemoryBudget query_memory_budget() const;
    void log_memory_budget(const char *where) const;
    // At the first memory-log interval: log shaders served from shaders.pack vs loose files and
    // start the background pack refresh (shader_pack.h).
    void shader_pack_tick();
    bool shader_pack_ticked_ = false;
    std::thread shader_pack_thread_;
    std::atomic<bool> shader_pack_cancel_{false};
    void create_image_memory(CachedTexture &texture, const VkImageCreateInfo &info, bool cached = false);
    bool bind_cached_image_memory(CachedTexture &texture, const VkMemoryRequirements &requirements, uint32_t memory_type);
    void release_cached_image_memory(CachedTexture &texture);
    // Texture lifetime: a cached image lives until the storage it was created from is released
    // (its memory pool finalized). retire_textures_locked unlinks every cache entry and pointer to
    // the matching images at once and queues their destruction behind the GPU's last ticket.
    uint64_t retire_textures_locked(uint64_t start, uint64_t end, bool by_guest_address);
    void flush_deferred_textures(uint64_t fence_ticket);
    void destroy_texture(CachedTexture &texture);
    bool reclaim_completed_snapshots(uint64_t min_idle_tickets = 0);
    BufferAlloc create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props,
                              bool map_persistently, bool optional_mirror = false);
    void destroy_buffer(BufferAlloc &buf);
    VkDescriptorPool create_descriptor_pool();
    bool allocate_staging(FrameSlot &slot, VkDeviceSize bytes, VkDeviceSize align,
                          VkBuffer &out_buf, VkDeviceSize &out_off, uint8_t *&out_ptr);

    CachedTexture *get_or_create_texture(const pc_aot::NvnTexture &tex, bool upload_from_guest, VkCommandBuffer cmd);
    VkImageView get_or_create_subview(CachedTexture &tex, const SubViewKey &key);
    void prepare_textures_for_layout(VkCommandBuffer cmd, const ProgramLayout &layout,
                                     const pc_nvn_pipeline_state *graphics_state, uint32_t fragment_outputs = 0);
    void snapshot_attachment(VkCommandBuffer cmd, CachedTexture &source,
                             uint32_t base_level = 0, uint32_t level_count = UINT32_MAX);
    void transition_image(VkCommandBuffer cmd, CachedTexture &tex, VkImageLayout new_layout);
    VkRenderPass get_or_create_render_pass(const RenderPassKey &key);
    VkFramebuffer get_or_create_framebuffer(const FramebufferKey &key);
    const char *ensure_render_pass(VkCommandBuffer cmd);
    void end_render_pass(VkCommandBuffer cmd);
    CachedTexture *get_or_create_staged_block_rt(VkFormat format, uint32_t width, uint32_t height, uint32_t layers, uint32_t slot);
    void ensure_staged_block_buffer(VkDeviceSize bytes);
    void load_staged_block_rt(VkCommandBuffer cmd, const ActiveStagedBlockRt &s);
    void publish_staged_block_rt(VkCommandBuffer cmd, const ActiveStagedBlockRt &s);
    void clear_depth_with_load_op(VkCommandBuffer cmd, const VkRect2D &rect,
                                  VkImageAspectFlags aspects, VkClearDepthStencilValue value);
    void draw_partial_clear(VkCommandBuffer cmd, const VkRect2D &rect,
                            int32_t color_index, uint8_t color_mask, const float rgba[4],
                            bool write_depth, float depth,
                            bool write_stencil, uint8_t stencil_ref, uint8_t stencil_mask);
    void write_counter_host(uint64_t addr, uint64_t counter, uint64_t timestamp);
    void invalidate_known_counters(uint64_t addr, uint64_t size);
    bool is_device_local_addr(uint64_t addr) const;
    void poll_completed_fences();
    void poll_pending_pipelines();
    void sync_tex_pool_cache();
    void sync_samp_pool_cache();
    bool binding_uses_tex(uint32_t tex_id) const;
    bool binding_uses_samp(uint32_t samp_id) const;
    const CachedTexPoolEntry *resolve_tex_pool_entry(uint32_t tex_id, VkCommandBuffer cmd, bool upload_from_guest);
    const CachedSampPoolEntry *resolve_samp_pool_entry(uint32_t samp_id);
    VkSampler get_sampler_by_id(uint32_t samp_id);
    static VkDescriptorSet desc_cache_find(const FrameSlot &slot, uint64_t sig_lo, uint64_t sig_hi);
    static void desc_cache_insert(FrameSlot &slot, uint64_t sig_lo, uint64_t sig_hi, VkDescriptorSet set);
    void reset_slot_descriptors(FrameSlot &slot);
    bool allocate_descriptor_set_batched(FrameSlot &slot, VkDescriptorSetLayout set_layout, VkDescriptorSet &out);
    uint64_t layout_ub_range_gen(const ProgramLayout &layout) const;
    void invalidate_pool_mru(const PoolEntry *target = nullptr);
    void rebuild_pools_sorted();
    void invalidate_desc_fastpath();
    uint64_t submit_command_stream(uint32_t origin_mode, std::span<const uint8_t> stream,
                                   std::vector<uint8_t> *owned);
    uint64_t execute_submit_locked(std::unique_lock<std::mutex> &lock, uint64_t ticket,
                                   uint32_t origin_mode, std::span<const uint8_t> stream);
    void execute_present_locked(std::unique_lock<std::mutex> &lock, const pc_aot::NvnTexture &texture,
                                const NVNrectangle &crop, uint32_t fb_w, uint32_t fb_h,
                                double paced_frame_ms, double paced_max_ms);
    void drain_pending_flushes_locked();
    void drain_submit_queue();
    void pump_window_events_if_owner();
    template <typename Pred>
    void wait_submit_cv_pumping_events(std::unique_lock<std::mutex> &qlock, Pred pred);
    void handle_window_close_if_requested();
    void apply_window_icon();
    void publish_linear_color(VkCommandBuffer cmd, CachedTexture &texture);
    void complete_through_fence_locked(uint64_t fence_ticket, bool has_engine_mutex);
    void complete_through(uint64_t fence_ticket);
    void retire_pool_buffer(PoolEntry &pool);
    void retire_buffer_deferred(BufferAlloc &buf);
    bool can_mirror_pool(const PoolEntry &pool) const;
    void demote_pool_mirror(PoolEntry &pool);
    void demote_mirror_for_addr(uint64_t addr);
    void sync_mirrored_pools(VkCommandBuffer cmd);
    PoolEntry *find_buffer_pool(uint64_t addr, VkDeviceSize &offset, VkDeviceSize &available);
    void resolve_guest_buffer_with_mirror(uint64_t addr, pc_nvn_buffer *out_gpu, pc_nvn_buffer *out_mirror);
    void flush_deferred_buffers(uint64_t fence_ticket);
    void apply_viewport_and_scissor(VkCommandBuffer cmd, bool fit_ui = false);
    void set_present_destination(VkCommandBuffer cmd, VkImage image, VkImageBlit &blit) const;
    const char *bind_descriptors_for_layout(VkCommandBuffer cmd, VkPipelineBindPoint bind_point,
                                            const ProgramLayout &layout, const BoundProgram &prog,
                                            VkPipelineLayout override_pipe_layout = VK_NULL_HANDLE);

    // Replay callbacks (invoked from pc_nvn_replay under mutex_)
    void materialize_device_local_pool(PoolEntry &pool);
    void materialize_pool_buffer(PoolEntry &pool);
    bool read_guest_ubo_bytes(uint64_t addr, void *dst, size_t len) const;
    uint64_t pending_ub_range_gen(uint64_t addr, uint64_t size) const;
    void flush_pending_ub_updates(VkCommandBuffer cmd);
    void resolve_guest_buffer(uint64_t addr, VkBufferUsageFlags usage, pc_nvn_buffer *out);
    const char *cb_bind_program(VkCommandBuffer cmd, const void *program, int32_t stages);
    const char *cb_prepare_draw(VkCommandBuffer cmd, uint32_t primitive, const pc_nvn_pipeline_state *pipeline);
    const char *cb_set_rt(VkCommandBuffer cmd, const p_set_rt *rt, const uint8_t *snaps, size_t snap_bytes);
    const char *cb_clear_color(VkCommandBuffer cmd, const p_clear_color *clear);
    const char *cb_clear_ds(VkCommandBuffer cmd, const p_clear_ds *clear);
    const char *cb_set_viewports(VkCommandBuffer cmd, const p_viewports *vp);
    const char *cb_set_scissor(VkCommandBuffer cmd, const p_scissor *sc);
    const char *cb_set_depth_range(VkCommandBuffer cmd, const p_depth_range *dr);
    const char *cb_update_ub(VkCommandBuffer cmd, uint64_t dst_addr, const void *data, uint64_t size);
    const char *cb_copy_b2b(VkCommandBuffer cmd, uint64_t src, uint64_t dst, uint64_t size);
    uint64_t cpu_readback_address(uint64_t addr, uint64_t size, const char *operation);
    struct BufferImageCopy {
        VkBufferImageCopy region{};
        VkDeviceSize texel_bytes = 0, span = 0, row_bytes = 0, row_pitch = 0, slice_pitch = 0;
        uint32_t rows = 0, slices = 0;
    };
    static const char *describe_buffer_image_copy(const CachedTexture &ct, uint32_t target,
                                                   const p_copy_b2t &cp, const p_copy_strides *strides,
                                                   const pc_nvn_buffer &buffer, BufferImageCopy &copy);
    const char *cb_copy_b2t(VkCommandBuffer cmd, const p_copy_b2t *cp, const void *tex_snap, const p_copy_strides *strides);
    const char *cb_copy_t2b(VkCommandBuffer cmd, const p_copy_b2t *cp, const void *tex_snap, const p_copy_strides *strides);
    const char *cb_copy_t2t(VkCommandBuffer cmd, const p_copy_t2t *cp, const void *src_snap, const void *dst_snap);
    const char *cb_clear_buf(VkCommandBuffer cmd, const p_clear_buf *cb);
    const char *cb_clear_tex(VkCommandBuffer cmd, const p_clear_tex *ct, const void *tex_snap);
    const char *clear_compressed_texture(VkCommandBuffer cmd, CachedTexture &texture, const p_clear_tex &clear);
    const char *cb_dispatch(VkCommandBuffer cmd, const p_dispatch *dp);
    const char *cb_barrier(VkCommandBuffer cmd, int32_t bits);
    const char *cb_signal_event(VkCommandBuffer cmd, uint64_t addr, uint32_t mode, uint32_t val);
    const char *cb_reset_counter(VkCommandBuffer cmd, uint64_t type);
    const char *cb_report_counter(VkCommandBuffer cmd, uint64_t type, uint64_t addr);
    const char *cb_draw_tex(VkCommandBuffer cmd, const p_draw_tex *dt);
    const char *cb_prepare_indices(int32_t prim, int32_t itype, uint64_t ibuf, int32_t count, int32_t first,
                                   uint32_t prim_restart_en, uint32_t prim_restart_idx,
                                   pc_nvn_buffer *out_buf, VkIndexType *out_type, uint32_t *out_count);
    uint32_t cb_read_u32(uint64_t addr);
    int cb_eval_render_cond(int32_t mode, uint64_t addr);
    VkCommandBuffer cb_maybe_split(VkCommandBuffer cmd, int *out_rebind_vb_ib);

#ifdef INKYPAINT_PC_WINDOW
    void init_window_swapchain();
    void recreate_swapchain(uint32_t w, uint32_t h);
    void destroy_swapchain();
    void start_present_worker();
    void stop_present_worker();
    void queue_window_present(VkCommandBuffer cmd, VkFence fence, VkSemaphore acquire, uint32_t image);
    struct WindowPresentJob {
        VkCommandBuffer cmd;
        VkFence fence;
        VkSemaphore acquire;
        VkSemaphore ready;
        VkSwapchainKHR swapchain;
        uint32_t image;
    };
    VkResult submit_window_blit(const WindowPresentJob &job);
    VkResult present_window_image(const WindowPresentJob &job);
    std::thread present_worker_;
    std::mutex present_mutex_;
    std::condition_variable present_cv_;
    WindowPresentJob present_job_{};
    std::pair<VkResult, VkResult> present_result_{VK_SUCCESS, VK_SUCCESS};
    bool present_stopping_ = false;
    std::atomic<bool> present_pending_{false};
    bool present_posted_ = false;
    bool present_needs_recreate_ = false;
#ifdef INKYPAINT_PC_MAC_WINDOW
    std::unique_ptr<MacWindow> mac_window_;
#else
    void toggle_fullscreen();
    GLFWwindow *glfw_window_ = nullptr;
    bool is_fullscreen_ = false;
    bool fullscreen_key_was_down_ = false;
    int saved_win_x_ = 100;
    int saved_win_y_ = 100;
    int saved_win_w_ = 1280;
    int saved_win_h_ = 720;
#endif
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchain_format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapchain_extent_{};
    std::vector<VkImage> swapchain_images_;
    std::vector<VkSemaphore> present_sems_;
    struct PresentSlot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkSemaphore acquire_sem = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
    };
    VkCommandPool present_cmd_pool_ = VK_NULL_HANDLE;
    std::array<PresentSlot, 2> present_slots_{};
    size_t next_present_slot_ = 0;
#endif

    pc_aot::HorizonBoot &horizon_;
    EngineConfig config_;
    mutable std::mutex mutex_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_properties_{};
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkQueue present_queue_ = VK_NULL_HANDLE;
    void wait_window_present();
    VkResult submit_graphics(const VkSubmitInfo &info, VkFence fence);
    VkResult wait_graphics_idle();
    VkResult wait_device_idle();
    uint32_t queue_family_ = 0;
    uint32_t present_family_ = 0;
    std::string device_name_;
    bool device_lost_ = false;
    bool supports_logic_op_ = false;
    bool supports_depth_clamp_ = false;
    bool supports_depth_bias_clamp_ = false;
    bool supports_fill_non_solid_ = false;
    bool supports_anisotropy_ = false;
    bool supports_astc_ldr_ = false;
    bool supports_d24_s8_ = false;
    bool supports_x8_d24_ = false;
    VkFormat resolve_depth_format(VkFormat vk) const noexcept;
    bool supports_occlusion_query_precise_ = false;
    bool supports_depth_clip_control_ = false;
    bool supports_depth_bias_control_ = false;
    bool supports_depth_bias_unorm_ = false;
#ifdef VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME
    PFN_vkCmdSetDepthBias2EXT pfn_cmd_set_depth_bias2_ = nullptr;
#endif
#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
    bool has_gpu_markers_ = false;
    PFN_vkCmdWriteBufferMarkerAMD pfn_cmd_write_buffer_marker_ = nullptr;
#endif
    DynamicStateCaps dyn_caps_{};
    bool all_eds_dynamic_ = false;
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME
    PFN_vkCmdSetCullModeEXT pfn_cmd_set_cull_mode_ = nullptr;
    PFN_vkCmdSetFrontFaceEXT pfn_cmd_set_front_face_ = nullptr;
    PFN_vkCmdSetPrimitiveTopologyEXT pfn_cmd_set_primitive_topology_ = nullptr;
    PFN_vkCmdSetDepthTestEnableEXT pfn_cmd_set_depth_test_enable_ = nullptr;
    PFN_vkCmdSetDepthWriteEnableEXT pfn_cmd_set_depth_write_enable_ = nullptr;
    PFN_vkCmdSetDepthCompareOpEXT pfn_cmd_set_depth_compare_op_ = nullptr;
    PFN_vkCmdSetStencilTestEnableEXT pfn_cmd_set_stencil_test_enable_ = nullptr;
    PFN_vkCmdSetStencilOpEXT pfn_cmd_set_stencil_op_ = nullptr;
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME
    PFN_vkCmdSetRasterizerDiscardEnableEXT pfn_cmd_set_rasterizer_discard_enable_ = nullptr;
    PFN_vkCmdSetDepthBiasEnableEXT pfn_cmd_set_depth_bias_enable_ = nullptr;
    PFN_vkCmdSetPrimitiveRestartEnableEXT pfn_cmd_set_primitive_restart_enable_ = nullptr;
    PFN_vkCmdSetLogicOpEXT pfn_cmd_set_logic_op_ = nullptr;
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    PFN_vkCmdSetDepthClampEnableEXT pfn_cmd_set_depth_clamp_enable_ = nullptr;
    PFN_vkCmdSetPolygonModeEXT pfn_cmd_set_polygon_mode_ = nullptr;
    PFN_vkCmdSetAlphaToCoverageEnableEXT pfn_cmd_set_alpha_to_coverage_enable_ = nullptr;
    PFN_vkCmdSetLogicOpEnableEXT pfn_cmd_set_logic_op_enable_ = nullptr;
    PFN_vkCmdSetColorBlendEnableEXT pfn_cmd_set_color_blend_enable_ = nullptr;
    PFN_vkCmdSetColorBlendEquationEXT pfn_cmd_set_color_blend_equation_ = nullptr;
    PFN_vkCmdSetColorWriteMaskEXT pfn_cmd_set_color_write_mask_ = nullptr;
    PFN_vkCmdSetDepthClipNegativeOneToOneEXT pfn_cmd_set_depth_clip_neg_one_ = nullptr;
#endif
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    PFN_vkCmdSetVertexInputEXT pfn_cmd_set_vertex_input_ = nullptr;
#endif
    bool async_skip_draws_ = true;
    bool is_discrete_gpu_ = false;
    uint32_t vendor_id_ = 0;
    bool amd_windows_ = false;
    bool amd_clear_draw_ = false;
    bool amd_split_bc_uploads_ = false;
    bool amd_staged_block_rt_ = false;
    bool amd_proprietary_driver_ = false;
    bool amd_serial_pipeline_builds_ = false;
    bool is_radv_ = false;
    bool force_host_import_ = false;
    uint64_t host_imported_bytes_ = 0;
    uint32_t max_submit_parts_ = MaxSubmitParts;
    uint64_t occ_trace_start_ = 0;
    uint32_t log_occ_count_ = 0;
    uint64_t readback_trace_start_ = 0;
    uint32_t readback_trace_count_ = 0;
    VkShaderStageFlags subgroup32_stages_ = 0;
    uint32_t max_workgroup_subgroups_ = 0;
    std::mutex pipeline_driver_mutex_;
    bool use_depth_load_clear_ = false;
    uint64_t draws_at_submit_start_ = 0;
    uint64_t dispatches_at_submit_start_ = 0;
    bool mirror_enabled_ = false;
    uint64_t mirror_budget_bytes_ = 0;
    MemoryBudget mirror_heap_budget_{};
    uint64_t mirror_budget_epoch_ = 0;
    uint64_t mirror_allocation_failed_epoch_ = 0;
    VkDeviceSize cached_image_bytes_ = 0;
    uint64_t mirror_bytes_used_ = 0;
    uint32_t mirror_pool_count_ = 0;
    uint32_t mirror_demoted_count_ = 0;
    std::vector<uint64_t> write_watch_scratch_;
    std::vector<uint64_t> lin_dirty_pages_;
    std::vector<VkBufferCopy> mirror_copy_scratch_;
    uint64_t active_submit_ticket_ = 0;
    bool supports_external_memory_host_ = false;
    bool supports_push_descriptor_ = false;
    bool supports_pipeline_feedback_ = false;
    bool supports_pipeline_cache_control_ = false;
    bool supports_graphics_libraries_ = false;
    bool supports_attachment_feedback_ = false;
    bool supports_attachment_store_none_ = false;
    bool supports_robustness2_ = false;
    bool supports_device_fault_ = false;
    bool supports_memory_budget_ = false;
    std::atomic<bool> fault_logged_{false};
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
    PFN_vkGetDeviceFaultInfoEXT pfn_get_device_fault_info_ = nullptr;
#endif
    uint32_t max_push_descriptors_ = 0;
    uint32_t max_dynamic_ubos_ = 0;
    VkDeviceSize min_ubo_align_ = 256;
    VkDeviceSize max_ubo_range_ = 65536;
    VkDeviceSize min_ssbo_align_ = 16;
    VkDeviceSize max_ssbo_range_ = 134217728;
    uint32_t max_vertex_attr_offset_ = 2047;
    uint32_t max_vertex_stride_ = 2048;
    VkFormatProperties cached_format_props(VkFormat fmt);
    std::unordered_map<VkFormat, VkFormatProperties> format_props_cache_;
    std::array<uint8_t, 256> vertex_fmt_supported_{};
    const CompiledShader *last_draw_vs_ = nullptr;
    const CompiledShader *last_draw_fs_ = nullptr;
    const CompiledShader *last_dispatch_cs_ = nullptr;
    PFN_vkCmdPushDescriptorSetKHR pfn_cmd_push_descriptor_set_ = nullptr;
    VkDeviceSize host_mem_align_ = 0x1000;
    PFN_vkGetMemoryHostPointerPropertiesEXT pfn_get_host_ptr_props_ = nullptr;
    VkCommandPool upload_cmd_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer upload_cmd_ = VK_NULL_HANDLE;
    VkFence upload_fence_ = VK_NULL_HANDLE;
    float max_anisotropy_ = 1.0f;
    float max_lod_bias_ = 15.0f;
    std::array<float, 2> point_size_range_{1.0f, 1.0f};
    float timestamp_period_ns_ = 0.0f;
    double acc_gpu_ms_ = 0.0;
    double acc_frame_ms_ = 0.0;
    uint32_t acc_timed_frames_ = 0;
    double acc_rec_ms_ = 0.0;
    double acc_pres_ms_ = 0.0;
    double acc_ub_ms_ = 0.0;
    double last_submit_gpu_ms_ = 0.0;
    double last_submit_rec_ms_ = 0.0;
    uint32_t last_submit_passes_ = 0;
    uint32_t last_submit_ubs_ = 0;
    [[maybe_unused]] uint64_t prev_hud_draws_ = 0;
    [[maybe_unused]] uint64_t prev_hud_wait_us_ = 0;
    std::atomic<uint64_t> acc_wait_us_{0};
    std::atomic<uint64_t> total_wait_us_{0};
    PerfOverlay perf_overlay_;
    PerfOverlay notice_overlay_;
    std::atomic<bool> perf_overlay_enabled_{false};
    // The launcher-drawn in-game overlay (Shift+Tab / Home); a no-op without the launcher.
    GameOverlay game_overlay_;
    [[maybe_unused]] bool f3_was_down_ = false;
    uint64_t last_log_desc_hits_ = 0;
    uint64_t last_log_skip_program_ = 0;
    uint64_t last_log_skip_async_ = 0;
    uint64_t last_log_skip_shadow_ = 0;
    uint64_t last_log_skip_env_ = 0;
    uint64_t last_log_tex_misses_ = 0;
    bool draw_summary_ = false;
    uint64_t last_log_tex_resolves_ = 0;
    uint64_t last_log_samp_resolves_ = 0;
    uint64_t last_log_pool_switches_ = 0;
    uint64_t last_log_pool_syncs_ = 0;
    uint64_t last_log_samp_syncs_ = 0;
    uint64_t last_log_desc_writes_ = 0;
    uint64_t acc_submits_ = 0;
    uint64_t acc_parts_ = 0;
    uint64_t acc_passes_ = 0;
    uint64_t acc_barriers_skipped_ = 0;
    uint64_t acc_ub_updates_ = 0;
    uint64_t acc_occ_reports_ = 0;
    // Opt-in recorder-phase profile (DM_PC_REC_PROF=<hex rates>, see rec_prof_rate_init): where the
    // draw-recording time inside a submission goes. Zero cost when off.
    // On by default: one submission in `rec_prof_stride_` is timed by phase (DM_PC_REC_PROF=0 turns
    // it off, =1 times every submission), so a normal log says where a frame's recording time goes.
    bool rec_prof_on_ = true;
    bool rec_prof_sample_ = false;
    uint32_t rec_prof_submits_ = 0;
    uint32_t rec_prof_stride_ = 8;
    double rec_prof_tex_ms_ = 0.0;
    double rec_prof_desc_ms_ = 0.0;
    double rec_prof_pipe_ms_ = 0.0;
    double rec_prof_state_ms_ = 0.0;
    double rec_prof_ub_ms_ = 0.0;
    double rec_prof_pass_ms_ = 0.0;
    double rec_prof_front_ms_ = 0.0;   // draw prologue: skip decisions, uniform range query
    double rec_prof_tail_ms_ = 0.0;    // after the dynamic state: bookkeeping
    double rec_prof_pass_begin_ms_ = 0.0; // ensure_render_pass + occlusion start
    double rec_prof_vin_ms_ = 0.0;     // vkCmdSetVertexInputEXT
    double rec_prof_vp_ms_ = 0.0;      // viewport / scissor application
    // Time per replayed record opcode: what the replay loop itself spends, by operation.
    std::array<double, 64> rec_prof_op_ms_{};
    std::array<uint64_t, 64> rec_prof_op_n_{};
    double rec_prof_split_ms_ = 0.0;   // cb_maybe_split, including the present wait a split submit does
    uint64_t rec_prof_draw_emit_ns_ = 0;
    uint64_t rec_prof_draw_emit_n_ = 0;
    uint32_t rec_prof_last_op_ = 0;
    std::chrono::steady_clock::time_point rec_prof_op_t_{};
    bool rec_prof_op_open_ = false;
    uint32_t rec_prof_sampled_ = 0;    // submissions timed this window, for exact per-submit means
    // DM_PC_TEXMISS_LOG=1: name every texture binding that falls back to the dummy (black) texture.
    bool tex_miss_log_ = false;
    std::unordered_set<uint64_t> tex_miss_logged_;
    uint32_t max_vertex_divisor_ = 1;
    uint32_t max_vertex_bindings_ = 16;

    ShaderLibrary shader_lib_;
    SamplerCache sampler_cache_;
    BufferAlloc dummy_ubo_;
    BufferAlloc support_ubo_;
    BufferAlloc sblen_ubo_;
    CachedTexture dummy_texture_;

    std::array<FrameSlot, FramesInFlight> frames_{};
    uint32_t current_frame_ = 0;
    FrameSlot *active_slot_ = nullptr;
    VkCommandBuffer active_cmd_ = VK_NULL_HANDLE;
    uint32_t part_idx_ = 0;
    uint32_t part_draws_ = 0;
    uint32_t split_draws_ = 480;
    bool split_submit_enabled_ = true;
    uint64_t gpu_work_epoch_ = 1;
    VkCommandBuffer last_barrier_cmd_ = VK_NULL_HANDLE;
    uint64_t last_barrier_epoch_ = 0;
    uint32_t last_barrier_bits_ = 0;
    uint64_t next_ticket_ = 1;
    uint64_t last_gpu_ticket_ = 0; // Protected by mutex_, set after a successful fenced submit.
    uint64_t completed_ticket_ = 0;
    std::atomic<size_t> pending_host_events_{0};
    uint64_t submit_epoch_ = 1;
    bool skip_missing_shaders_ = false;
    std::unordered_set<std::string> missing_shader_keys_;
    std::unordered_set<std::string> failed_xlate_keys_;
    std::filesystem::path dmsh_xlate_path_;
    bool dmsh_xlate_searched_ = false;
    uint32_t runtime_xlate_count_ = 0;
    std::unordered_set<std::string> screen_ui_shaders_;
    std::unordered_set<uint64_t> missing_programs_;
std::unordered_set<uint64_t> read_texel_warns_;
    // Textures whose guest data could not be read at all; named once each.
    std::unordered_set<uint64_t> uploaded_warn_;
uint32_t t2b_trace_count_ = 0;

    // Memory pools keyed by storage_addr (for O(log N) range lookup) + pool_guest_addr index
    std::map<uint64_t, PoolEntry> pools_by_storage_;
    struct PoolRange {
        uint64_t start = 0;
        PoolEntry *pool = nullptr;
    };
    std::vector<PoolRange> pools_sorted_;
    struct PoolMru {
        uint64_t start = 0;
        uint64_t end = 0;
        uint64_t available_end = 0;
        uint64_t base_off = 0;
        uint64_t vmem_gen = 0;
        PoolEntry *pool = nullptr;
    };
    std::array<PoolMru, 16> pool_mru_{};
    std::array<PoolMru, 4096> pool_page_cache_{};
    uint32_t pool_mru_next_ = 0;
    std::unordered_map<uint64_t, uint64_t> pool_guest_to_storage_;
    struct DeferredBuffer {
        uint64_t ticket = 0;
        BufferAlloc buf;
    };
    std::deque<DeferredBuffer> deferred_buffers_;
    struct DeferredTexture {
        uint64_t ticket = 0;
        CachedTexture tex;
    };
    std::deque<DeferredTexture> deferred_textures_;
    struct DeferredFramebuffer {
        uint64_t ticket = 0;
        VkFramebuffer fb = VK_NULL_HANDLE;
    };
    std::deque<DeferredFramebuffer> deferred_framebuffers_;
    uint64_t textures_retired_total_ = 0;
    // NVN virtual pools (guest pool object -> reserved range). The engine keeps no pool entry for
    // them, but textures are keyed by their virtual addresses, so finalize must find the range.
    std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> virtual_pools_;

    std::unordered_map<uint64_t, BoundProgram> programs_;
    BoundProgram *bound_gfx_prog_ = nullptr;
    std::unordered_map<TextureKey, CachedTexture, TextureKeyHash> textures_;
    std::vector<CachedTexture *> cpu_uploaded_textures_;
    std::unordered_map<uint64_t, CachedTexture *> tex_by_serial_;
    uint64_t desc_resource_epoch_ = 1;
    uint32_t tex_cache_epoch_ = 1;
    std::unordered_map<uint64_t, TexPoolTable> tex_pools_;
    TexPoolTable *cur_tex_pool_ = nullptr;
    uint64_t cur_tex_pool_addr_ = 0;
    uint32_t samp_cache_epoch_ = 1;
    std::unordered_map<uint64_t, SampPoolTable> samp_pools_;
    SampPoolTable *cur_samp_pool_ = nullptr;
    uint64_t cur_samp_pool_addr_ = 0;
    uint64_t pool_table_clock_ = 0;
    std::vector<PreparedTexBinding> prepared_tex_bindings_;
    const ProgramLayout *prepared_tex_layout_ = nullptr;
    std::unordered_map<const CachedTexture *, FeedbackSnapshot> feedback_snapshots_;
    std::array<const CachedTexture *, 9> draw_feedback_sources_{};
    bool has_draw_feedback_ = false;
    uint64_t feedback_epoch_ = 0;
    VkPipelineLayout clear_pipe_layout_ = VK_NULL_HANDLE;
    VkShaderModule clear_vs_module_ = VK_NULL_HANDLE;
    std::array<VkShaderModule, 8> clear_fs_modules_{};
    std::unordered_map<ClearPipeKey, VkPipeline, ClearPipeKeyHash> clear_pipelines_;
    std::unordered_map<RenderPassKey, VkRenderPass, RenderPassKeyHash> render_passes_;
    std::unordered_map<FramebufferKey, VkFramebuffer, FramebufferKeyHash> framebuffers_;
    std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> graphics_pipelines_;
    // Draws wait this long for a background pipeline compile, then skip until it lands. A driver that
    // needs longer (a spilled allocation, a pathological shader) must not freeze the frame.
    uint32_t async_pipeline_wait_ms_ = 100;
    std::unordered_set<PipelineKey, PipelineKeyHash> slow_pipelines_;
    std::unordered_set<VkShaderModule> slow_pipelines_cs_;
    const std::pair<const PipelineKey, VkPipeline> *last_graphics_pipeline_ = nullptr;
    struct PipeHotEntry {
        size_t hash = 0;
        const std::pair<const PipelineKey, VkPipeline> *entry = nullptr;
    };
    std::array<PipeHotEntry, 64> pipe_hot_cache_{};
    PipelineKey pipe_key_scratch_{};
    GraphicsPipelineLibraries graphics_libraries_;
    std::unordered_map<VkShaderModule, VkPipeline> compute_pipelines_;
    struct PipelineResult {
        VkPipeline pipeline = VK_NULL_HANDLE;
        const char *error = nullptr;
        std::chrono::steady_clock::duration elapsed{};
        VkPipelineCreationFeedback feedback{};
    };
    std::unordered_map<PipelineKey, std::future<PipelineResult>, PipelineKeyHash> pending_pipelines_;
    std::unordered_map<VkShaderModule, std::future<PipelineResult>> pending_compute_pipelines_;
    std::mutex pipeline_work_mutex_;
    std::condition_variable pipeline_work_ready_;
    std::deque<std::packaged_task<void()>> pipeline_work_;
    bool pipeline_workers_stop_ = false;
    std::vector<std::thread> pipeline_workers_;
    std::chrono::steady_clock::time_point next_cache_save_{};
    std::atomic<uint64_t> saved_pipeline_misses_{0};
    std::atomic<bool> cache_save_in_flight_{false};
    uint64_t pipeline_cache_changes_ = 0;

    // Persistent queue-level replay state across submissions
    pc_nvn_pipeline_state pipeline_state_{};
    uint64_t bound_gfx_program_ = 0;
    uint64_t bound_cs_program_ = 0;
    uint32_t current_origin_ = NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT;
    uint64_t bound_tex_pool_ = 0;
    uint64_t bound_samp_pool_ = 0;
    std::array<std::array<BufferBinding, 16>, 6> bound_ubos_{};
    std::array<std::array<BufferBinding, 16>, 6> bound_ssbos_{};
    std::array<std::array<uint64_t, 256>, 6> bound_textures_{};
    std::array<std::array<uint64_t, 128>, 6> bound_samplers_{};
    std::array<std::array<uint64_t, 16>, 6> bound_images_{};
    std::array<uint64_t, 6> ubo_gen_{1, 1, 1, 1, 1, 1};
    std::array<uint64_t, 6> ubo_size_gen_{1, 1, 1, 1, 1, 1};
    uint64_t ssbo_gen_ = 1;
    std::array<uint64_t, 6> handle_gen_{1, 1, 1, 1, 1, 1};

    // Per-submission shadow of inline cb_update_ub writes (Longshot RX_VK_UB_SNAPSHOT style):
    // avoids breaking active render passes on every nvnCommandBufferUpdateUniformBuffer call
    // and gives O(1) page-indexed lookups for bindless handles & UBO snapshots.
    struct PendingUbUpdate {
        uint64_t addr = 0;
        uint64_t size = 0;
        size_t data_off = 0;
        bool flushed = false;
    };
    struct UbSnapEntry {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceSize off = 0;
        uint64_t gen = 0;
        uint64_t epoch = 0;
        uint64_t key = 0;   // (address << 16) ^ size: verified so collisions only cost a rebuild
        // The range's contents as the CPU last assembled them: guest memory plus every inline write
        // that has landed. Guest memory itself never holds those writes until the submission ends, so
        // rebuilding a snapshot used to re-read and re-walk the whole range on every run of draws;
        // now a rebuild copies this shadow and patches only the writes that arrived since.
        std::vector<uint8_t> bytes;
        uint64_t applied_through = 0;  // pending_ub_updates_ entries already folded in
        uint64_t flush_gen = 0;        // linear_pool_flush_gen_ when the guest read happened
        bool ready = false;
    };
    struct UbPageBucket {
        uint64_t gen = 0;
        std::vector<size_t> idxs;
    };
    // Page -> bucket index, open-addressed and keyed by the exact page number. The unordered_map
    // this replaces was the hottest lookup of the recorder: resolving a draw's uniform ranges asks
    // for every page of every bound range, and each probe cost a pointer chase into a node. A flat
    // table is two cache lines at worst and has no aliasing (the old page bitset folded page numbers
    // modulo 4096, so unrelated pages looked dirty and forced the exact check).
    struct UbPageEntry {
        uint64_t page = UINT64_MAX;
        uint32_t bucket = 0;
    };
    std::vector<UbPageEntry> ub_page_table_;
    std::vector<UbPageBucket> ub_page_buckets_;
    uint32_t ub_page_table_count_ = 0;
    uint32_t ub_page_lookup(uint64_t page) const noexcept;
    uint32_t ub_page_insert(uint64_t page);
    void ub_page_rehash(size_t want);
    struct UbWriteSpan {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize start = 0;
        VkDeviceSize end = 0;
    };
    std::vector<PendingUbUpdate> pending_ub_updates_;
    std::vector<uint8_t> pending_ub_data_;
    std::vector<uint64_t> dirty_ub_pages_;
    uint64_t dirty_ub_min_page_ = UINT64_MAX;
    uint64_t dirty_ub_max_page_ = 0;
    // Direct-mapped snapshot cache for inline-updated UBOs: a hash map here cost a lookup (and
    // occasional rehash) per UBO binding of every draw, and a stale entry only costs a rebuild.
    std::array<UbSnapEntry, 256> ub_snap_cache_{};
    std::vector<UbWriteSpan> ub_flush_spans_;
    std::vector<uint8_t> occ_events_scratch_;
    struct UbRangeMemo {
        uint64_t addr, size, epoch, shadow_gen, result;
    };
    mutable std::array<UbRangeMemo, 128> ub_range_memo_{};
    // layout_ub_range_gen's answer depends only on the layout and the two binding generations, so a
    // run of draws with one program (and no uniform write between them) asks the same question
    // repeatedly. Verified, never assumed: a stale entry fails the comparison and recomputes.
    struct LayoutUbMemo {
        const ProgramLayout *layout = nullptr;
        uint64_t ubo_gen = 0;
        uint64_t shadow_gen = 0;
        uint64_t result = 0;
    };
    mutable std::array<LayoutUbMemo, 8> layout_ub_memo_{};
    uint64_t ubo_gen_sum() const noexcept;
    uint64_t ub_shadow_gen_ = 1;
    uint32_t pending_unflushed_ubs_ = 0;

    // Lock-free fast-path for host-imported pool flush/invalidate (prevents game thread stalling on submit_worker_)
    std::atomic<uint32_t> non_imported_cpu_pools_{0};
    std::atomic<uint64_t> linear_pool_flush_gen_{1};
    std::mutex flush_mutex_;
    std::vector<std::pair<uint64_t, uint64_t>> pending_pool_flushes_;
    std::vector<std::pair<uint64_t, uint64_t>> flush_drain_scratch_;

    // Active render-target & dynamic viewport/scissor state
    std::array<CachedTexture *, 8> active_color_{};
    std::array<VkImageView, 8> active_color_views_{};
    std::array<VkFormat, 8> active_color_formats_{};
    std::array<uint32_t, 8> active_color_levels_{};
    std::array<uint32_t, 8> active_color_base_layers_{};
    std::array<uint32_t, 8> active_color_layer_counts_{};
    uint32_t active_color_count_ = 0;
    uint32_t active_integer_targets_ = 0;
    uint8_t linear_color_mask_ = 0;
    uint8_t written_linear_colors_ = 0;
    std::unordered_map<StagedBlockRtKey, CachedTexture, StagedBlockRtKeyHash> staged_block_rts_;
    BufferAlloc staged_block_buf_{};
    std::array<ActiveStagedBlockRt, 8> active_staged_block_rt_{};
    uint8_t active_staged_block_mask_ = 0;
    uint8_t staged_block_needs_load_mask_ = 0;
    CachedTexture *active_depth_ = nullptr;
    VkImageView active_depth_view_ = VK_NULL_HANDLE;
    VkFormat active_depth_format_ = VK_FORMAT_UNDEFINED;
    uint32_t active_depth_level_ = 0;
    uint32_t active_depth_base_layer_ = 0;
    uint32_t active_depth_layer_count_ = 1;
    bool active_depth_read_only_ = false;
    bool active_depth_feedback_ = false;
    uint8_t active_color_general_mask_ = 0;
    uint8_t active_color_feedback_mask_ = 0;
    uint32_t active_rt_samples_ = 1;
    uint32_t active_rt_layers_ = 1;
    uint32_t active_rt_level_ = 0;
    VkExtent2D active_rt_extent_{1280, 720};
    RenderPassKey active_pipeline_pass_{};
    uint64_t active_pipeline_pass_hash_ = 0;
    VkPipeline last_bound_pipe_ = VK_NULL_HANDLE;
    VkDescriptorSet last_bound_gfx_dset_ = VK_NULL_HANDLE;
    VkPipelineLayout last_bound_gfx_layout_ = VK_NULL_HANDLE;
    uint32_t last_bound_dyn_count_ = 0;
    std::array<uint32_t, 16> last_bound_dyn_offsets_{};
    bool in_render_pass_ = false;
    bool occ_enabled_ = false;
    bool occ_needed_ = false;
    bool occ_active_ = false;
    uint32_t occ_cur_query_ = 0;
    uint64_t occ_running_total_ = 0;
    std::vector<uint32_t> occ_pending_queries_;
    std::vector<bool> occ_span_needed_;
    size_t occ_span_cursor_ = 0;
    std::unordered_map<uint64_t, uint64_t> known_counters_;
    std::unordered_map<uint64_t, uint64_t> same_submit_counters_;
    std::unordered_map<uint64_t, uint32_t> inflight_counters_;
    std::atomic_uint32_t inflight_counter_count_{0};

    // Active compute dispatch dimensions for CbufDriver0 (DMSH_C0_DISPATCH)
    std::array<uint32_t, 3> dispatch_dim_{1, 1, 1};
    VkBuffer dispatch_ind_buf_ = VK_NULL_HANDLE;
    VkDeviceSize dispatch_ind_off_ = 0;
    std::unordered_map<uint64_t, std::vector<CachedTexture *>> textures_by_address_;
    uint64_t diag_depth_ro_hits_ = 0;
    uint64_t diag_color_fb_hits_ = 0;
    uint64_t diag_tex_alias_hits_ = 0;
    uint64_t diag_c0_cs_hits_ = 0;

    // Reusable scratch buffers to avoid per-draw/per-upload heap allocations
    std::vector<uint8_t> idx_raw_scratch_;
    std::vector<uint32_t> idx_exp_scratch_;
    std::vector<uint8_t> tex_upload_scratch_;
    std::vector<uint8_t> astc_decode_scratch_;

    float vp_x_ = 0, vp_y_ = 0, vp_w_ = 1280, vp_h_ = 720;
    float depth_near_ = 0.0f, depth_far_ = 1.0f;
    bool vp_custom_ = false;
    VkRect2D scissor_{{0, 0}, {1280, 720}};
    bool scissor_custom_ = false;

    // Cached dynamic graphics state per active render pass to avoid redundant vkCmdSet* calls
    bool dyn_valid_ = false;
    bool dyn_alpha_valid_ = false;
    VkPipelineLayout dyn_alpha_layout_ = VK_NULL_HANDLE;
    uint32_t dyn_alpha_func_ = 0;
    float dyn_alpha_ref_ = 0.0f;
    bool dyn_depth_valid_ = false;
    bool dyn_color_valid_ = false;
    uint32_t dyn_state_gen_ = 0;
    uint32_t dyn_last_frag_out_map_ = 0;
    uint32_t dyn_last_int_targets_ = 0;
    uint32_t dyn_last_origin_ = UINT32_MAX;
    VkFormat dyn_last_depth_fmt_ = VK_FORMAT_UNDEFINED;
    bool dyn_last_depth_ro_ = false;
    bool dyn_vp_dirty_ = true;
    bool dyn_vp_fitted_ui_ = false;
    float dyn_blend_color_[4]{};
    float dyn_depth_bias_[3]{};
    bool dyn_depth_bias_float_ = false;
    uint32_t dyn_stencil_cmp_[2]{};
    uint32_t dyn_stencil_wr_[2]{};
    uint32_t dyn_stencil_ref_[2]{};
    float dyn_line_width_ = 1.0f;
    VkCullModeFlags dyn_cull_ = VK_CULL_MODE_NONE;
    VkFrontFace dyn_front_ = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPrimitiveTopology dyn_topo_ = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkBool32 dyn_dt_ = VK_FALSE;
    VkBool32 dyn_dw_ = VK_FALSE;
    VkCompareOp dyn_df_ = VK_COMPARE_OP_ALWAYS;
    VkBool32 dyn_st_ = VK_FALSE;
    std::array<uint32_t, 4> dyn_sop_f_{};
    std::array<uint32_t, 4> dyn_sop_b_{};
    VkBool32 dyn_rast_discard_ = VK_FALSE;
    VkBool32 dyn_depth_bias_en_ = VK_FALSE;
    VkBool32 dyn_prim_restart_ = VK_FALSE;
    VkLogicOp dyn_logic_op_ = VK_LOGIC_OP_COPY;
    VkBool32 dyn_logic_op_en_ = VK_FALSE;
    VkBool32 dyn_depth_clamp_ = VK_FALSE;
    VkPolygonMode dyn_poly_mode_ = VK_POLYGON_MODE_FILL;
    VkBool32 dyn_a2c_ = VK_FALSE;
    VkBool32 dyn_depth_neg1_ = VK_FALSE;
    uint32_t dyn_color_cnt_ = 0;
    std::array<VkBool32, 8> dyn_blend_en_{};
    std::array<VkColorComponentFlags, 8> dyn_color_mask_{};
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    std::array<VkColorBlendEquationEXT, 8> dyn_blend_eq_{};
#endif
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    bool dyn_vin_valid_ = false;
    uint32_t dyn_vin_locations_ = 0;
    uint32_t dyn_vin_gen_ = 0;
    uint32_t dyn_vin_bind_cnt_ = 0;
    uint32_t dyn_vin_attr_cnt_ = 0;
    std::array<VkVertexInputBindingDescription2EXT, PC_NVN_STREAMS> dyn_vin_bindings_{};
    std::array<VkVertexInputAttributeDescription2EXT, PC_NVN_ATTRIBUTES> dyn_vin_attrs_{};
#endif
    // Consecutive-draw descriptor & texture prep fast-skip state
    const ProgramLayout *last_desc_layout_ = nullptr;
    const CompiledShader *last_desc_vs_ = nullptr;
    const CompiledShader *last_desc_fs_ = nullptr;
    std::array<uint64_t, 6> last_desc_ubo_gen_{};
    uint64_t last_desc_ssbo_gen_ = 0;
    std::array<uint64_t, 6> last_desc_handle_gen_{};
    uint64_t last_desc_ub_gen_ = 0;
    uint64_t last_desc_ub_range_gen_ = 0;
    uint64_t last_desc_tex_pool_ = 0;
    uint64_t last_desc_samp_pool_ = 0;
    uint32_t last_desc_tex_epoch_ = 0;
    uint32_t last_desc_samp_epoch_ = 0;
    uint64_t last_desc_rt_gen_ = 0;
    uint64_t active_rt_gen_ = 1;
    std::array<float, 4> last_desc_vp_{};
    bool last_prep_has_rt_alias_ = true;

    // Async command submission & presentation worker thread (overlaps CPU Vulkan recording + present with guest AOT)
    struct PendingSubmit {
        bool is_present = false;
        uint64_t ticket = 0;
        uint32_t origin_mode = 0;
        std::vector<uint8_t> stream;
        pc_aot::NvnTexture present_tex{};
        NVNrectangle present_crop{};
        uint32_t present_fb_w = 0;
        uint32_t present_fb_h = 0;
        double paced_frame_ms = 0.0;
        double paced_max_ms = 0.0;
    };
    bool async_submit_enabled_ = false;
    std::mutex submit_q_mutex_;
    std::condition_variable submit_q_cv_;
    std::condition_variable submit_done_cv_;
    std::mutex fence_mutex_;
    std::condition_variable fence_waiter_cv_;
    std::deque<PendingSubmit> submit_queue_;
    std::vector<std::vector<uint8_t>> submit_buf_pool_;
    bool submit_worker_stop_ = false;
    uint64_t queued_ticket_ = 0;
    uint32_t queued_presents_ = 0;
    std::exception_ptr submit_error_;
    std::atomic<bool> submit_failed_{false};
    std::thread submit_worker_;
    std::atomic<uint64_t> submitted_ticket_{0};
    std::atomic<uint64_t> completed_ticket_atomic_{0};
    std::atomic<uint32_t> spin_wait_misses_{0};
    std::thread::id window_thread_id_{};
    std::atomic_bool window_closing_{false};
    // Throttled GLFW input cache (avoids 30+ Win32/XInput polls per frame across guest threads)
    void poll_window_input_locked(std::chrono::steady_clock::time_point now, bool &should_close);
    std::mutex input_cache_mutex_;
    pc_aot::NpadLiveState cached_input_{};
    pc_aot::NpadLiveState cached_pad_{};
    [[maybe_unused]] bool has_cached_input_ = false;
    std::chrono::steady_clock::time_point last_input_poll_{};
    // Mouse capture & raw cursor tracking (window thread only)
    void set_mouse_captured(bool capture);
    bool mouse_captured_ = false;
    bool mouse_was_captured_before_menu_ = false;
    bool has_last_cursor_ = false;
    double last_cursor_x_ = 0.0;
    double last_cursor_y_ = 0.0;
    // In-game overlay input (window thread only). Opening it frees the cursor;
    // closing it gives capture back if the game had it.
    void set_game_overlay_open(bool open);
    void overlay_cursor_px(double wx, double wy, float &x, float &y) const;
    bool overlay_restore_capture_ = false;
    bool overlay_home_was_down_ = false;
    uint64_t overlay_latched_buttons_ = 0;
    bool overlay_latched_stick_ = false;
    std::string dump_frame_path_;
    std::vector<uint64_t> dump_frames_;
    uint64_t passdump_frame_ = 0;
    uint64_t passdump_submit_ = 0;
    uint64_t stop_frame_ = 0;
    bool passdump_active_ = false;
    struct ScriptInput {
        uint64_t start = 0, end = 0, buttons = 0;
        int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    };
    std::vector<ScriptInput> input_script_;

    // Offscreen readback buffer & 60 fps pacer
    BufferAlloc readback_;
#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
    // GPU breadcrumbs: one marker per recorded operation, read back after a device loss. The ring
    // holds the marker value and the operation's name, so the fault names the command the GPU was
    // executing when it died.
    BufferAlloc gpu_markers_;
    uint32_t gpu_marker_count_ = 0;
    uint32_t gpu_marker_next_ = 0;
    std::vector<std::string> gpu_marker_ops_;
#endif
    std::vector<uint8_t> last_frame_rgba_;
    uint32_t last_frame_w_ = 0, last_frame_h_ = 0;
    std::chrono::steady_clock::time_point last_present_{};
    [[maybe_unused]] double last_paced_frame_ms_ = 0.0;
    double max_frame_ms_ = 0.0;
    std::chrono::steady_clock::time_point present_deadline_{};
#ifdef _WIN32
    void *present_timer_ = nullptr;
#endif
    int32_t paced_interval_ = 0;
    EngineStats stats_{};
};

} // namespace nvk
