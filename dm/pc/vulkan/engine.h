// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "format.h"
#include "horizon_boot.h"
#include "nvn_backend.h"
#include "pipeline_state.h"
#include "replay.h"
#include "sampler.h"
#include "shader_lib.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <span>
#include <string>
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

struct EngineConfig {
    std::filesystem::path shader_dir;
    std::filesystem::path pipeline_cache_path;
    bool windowed = false;
    uint32_t window_width = 1280;
    uint32_t window_height = 720;
    uint32_t target_fps = 60;
    std::string window_title = "Inkypaint (Vulkan)";
};

struct EngineStats {
    uint64_t submissions = 0;
    uint64_t presents = 0;
    uint64_t draws = 0;
    uint64_t dispatches = 0;
    uint64_t pipelines_compiled = 0;
    uint64_t descriptor_cache_hits = 0;
    uint64_t descriptor_sets_written = 0;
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
    static constexpr uint32_t FramesInFlight = 6;
    static constexpr uint32_t OccQueriesPerSlot = 2048;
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
    void on_texture_read_texels(const pc_aot::NvnTexture &texture) override;
    void on_program_set_shaders(const pc_aot::NvnProgramInfo &program) override;
    void on_program_finalize(uint64_t serial) override;
    uint64_t submit_commands(uint64_t queue_addr, uint32_t origin_mode,
                             std::span<const uint8_t> stream) override;
    void flush_queue(uint64_t queue_addr) override;
    void finish_queue(uint64_t queue_addr) override;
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
    struct BufferAlloc {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void *mapped = nullptr;
        VkDeviceSize size = 0;
        bool host_imported = false;
    };

    struct PoolEntry {
        uint64_t pool_guest_addr = 0;
        uint64_t storage_addr = 0;
        uint64_t size = 0;
        uint32_t flags = 0;
        uint64_t last_sync_epoch = 0;
        bool uses_explicit_flush = false;
        bool host_imported = false;
        bool device_local = false;
        BufferAlloc gpu;
    };

    struct FrameSlot {
        VkCommandPool cmd_pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkQueryPool occ_pool = VK_NULL_HANDLE;
        VkQueryPool ts_pool = VK_NULL_HANDLE;
        bool ts_written = false;
        uint32_t occ_next = 0;
        VkDescriptorPool desc_pool = VK_NULL_HANDLE;
        std::vector<VkDescriptorPool> overflow_desc_pools;
        BufferAlloc staging;
        VkDeviceSize staging_cursor = 0;
        std::vector<BufferAlloc> overflow_staging;
        VkDeviceSize overflow_staging_cursor = 0;
        uint64_t fence_ticket = 0;
        std::unordered_map<uint64_t, VkDescriptorSet> descriptor_cache;
        VkBuffer support_buf = VK_NULL_HANDLE;
        VkDeviceSize support_off = 0;
        float support_w = 0.0f, support_h = 0.0f;
        struct CachedDrvBuf {
            VkBuffer buf = VK_NULL_HANDLE;
            VkDeviceSize off = 0;
            uint64_t gen = 0;
        };
        std::array<CachedDrvBuf, 6> cached_c0{};
        std::array<CachedDrvBuf, 6> cached_c2{};
        std::array<CachedDrvBuf, 6> cached_cbsize{};
    };

    struct TextureKey {
        uint64_t address = 0;
        uint32_t width = 0, height = 0, depth = 0;
        uint32_t levels = 1, format = 0, target = 0, samples = 0;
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
            mix(k.samples);
            return static_cast<size_t>(h);
        }
    };

    struct SubViewKey {
        uint32_t base_level = 0, level_count = 1, base_layer = 0, layer_count = 1;
        VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_2D;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        uint16_t swizzle = 0; // packed 4x3-bit NVN swizzle | (noalpha << 12)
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
            return static_cast<size_t>(h);
        }
    };

    struct CachedTexture {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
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
        uint64_t linear_sync_epoch = 0;
        std::vector<uint64_t> linear_band_hashes;
        uint64_t serial = 0;
        bool is_linear = false;
        bool uploaded = false;
    };

    struct RenderPassKey {
        uint32_t color_count = 0;
        std::array<VkFormat, 8> color_formats{};
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        uint32_t samples = 1;
        uint8_t depth_read_only = 0;
        uint8_t color_general_mask = 0;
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
            mix((uint64_t(k.color_general_mask) << 8) | k.depth_read_only);
            return static_cast<size_t>(h);
        }
    };

    struct FramebufferKey {
        VkRenderPass pass = VK_NULL_HANDLE;
        uint32_t count = 0;
        std::array<VkImageView, 9> views{};
        uint32_t width = 0, height = 0;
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
            return static_cast<size_t>(h);
        }
    };

    struct BoundProgram {
        uint64_t serial = 0;
        const CompiledShader *vs = nullptr;
        const CompiledShader *fs = nullptr;
        const CompiledShader *gs = nullptr;
        const CompiledShader *tcs = nullptr;
        const CompiledShader *tes = nullptr;
        const CompiledShader *cs = nullptr;
        const ProgramLayout *gfx_layout = nullptr;
        const ProgramLayout *cs_layout = nullptr;
        VkPipeline compute_pipeline = VK_NULL_HANDLE;
    };

    struct BufferBinding { uint64_t addr = 0, size = 0; };

    void init_vulkan();
    void destroy_vulkan();
    uint32_t find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags flags) const;
    BufferAlloc create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props, bool map_persistently);
    void destroy_buffer(BufferAlloc &buf);
    VkDescriptorPool create_descriptor_pool();
    bool allocate_staging(FrameSlot &slot, VkDeviceSize bytes, VkDeviceSize align,
                          VkBuffer &out_buf, VkDeviceSize &out_off, uint8_t *&out_ptr);

    CachedTexture *get_or_create_texture(const pc_aot::NvnTexture &tex, bool upload_from_guest, VkCommandBuffer cmd);
    VkImageView get_or_create_subview(CachedTexture &tex, const SubViewKey &key);
    void prepare_textures_for_layout(VkCommandBuffer cmd, const ProgramLayout &layout, bool for_graphics);
    void transition_image(VkCommandBuffer cmd, CachedTexture &tex, VkImageLayout new_layout);
    VkRenderPass get_or_create_render_pass(const RenderPassKey &key);
    VkFramebuffer get_or_create_framebuffer(const FramebufferKey &key);
    const char *ensure_render_pass(VkCommandBuffer cmd);
    void end_render_pass(VkCommandBuffer cmd);
    void apply_viewport_and_scissor(VkCommandBuffer cmd);
    const char *bind_descriptors_for_layout(VkCommandBuffer cmd, VkPipelineBindPoint bind_point,
                                            const ProgramLayout &layout, const BoundProgram &prog);

    // Replay callbacks (invoked from pc_nvn_replay under mutex_)
    void materialize_device_local_pool(PoolEntry &pool);
    bool read_guest_ubo_bytes(uint64_t addr, void *dst, size_t len) const;
    bool has_pending_ub_for_range(uint64_t addr, uint64_t size) const;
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
    const char *cb_copy_b2t(VkCommandBuffer cmd, const p_copy_b2t *cp, const void *tex_snap, const p_copy_strides *strides);
    const char *cb_copy_t2b(VkCommandBuffer cmd, const p_copy_b2t *cp, const void *tex_snap, const p_copy_strides *strides);
    const char *cb_copy_t2t(VkCommandBuffer cmd, const p_copy_t2t *cp, const void *src_snap, const void *dst_snap);
    const char *cb_clear_buf(VkCommandBuffer cmd, const p_clear_buf *cb);
    const char *cb_clear_tex(VkCommandBuffer cmd, const p_clear_tex *ct, const void *tex_snap);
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

#ifdef INKYPAINT_PC_WINDOW
    void init_window_swapchain();
    void recreate_swapchain(uint32_t w, uint32_t h);
    void destroy_swapchain();
#ifdef INKYPAINT_PC_MAC_WINDOW
    std::unique_ptr<MacWindow> mac_window_;
#else
    GLFWwindow *glfw_window_ = nullptr;
#endif
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchain_format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapchain_extent_{};
    std::vector<VkImage> swapchain_images_;
    VkSemaphore acquire_sem_ = VK_NULL_HANDLE;
    VkSemaphore present_sem_ = VK_NULL_HANDLE;
#endif

    pc_aot::HorizonBoot &horizon_;
    EngineConfig config_;
    mutable std::mutex mutex_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    std::string device_name_;
    bool device_lost_ = false;
    bool supports_logic_op_ = false;
    bool supports_depth_clamp_ = false;
    bool supports_fill_non_solid_ = false;
    bool supports_anisotropy_ = false;
    bool supports_astc_ldr_ = false;
    bool supports_depth_clip_control_ = false;
    bool supports_external_memory_host_ = false;
    bool supports_push_descriptor_ = false;
    uint32_t max_push_descriptors_ = 0;
    PFN_vkCmdPushDescriptorSetKHR pfn_cmd_push_descriptor_set_ = nullptr;
    VkDeviceSize host_mem_align_ = 0x1000;
    PFN_vkGetMemoryHostPointerPropertiesEXT pfn_get_host_ptr_props_ = nullptr;
    VkCommandPool upload_cmd_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer upload_cmd_ = VK_NULL_HANDLE;
    VkFence upload_fence_ = VK_NULL_HANDLE;
    float max_anisotropy_ = 1.0f;
    float timestamp_period_ns_ = 0.0f;
    double acc_gpu_ms_ = 0.0;
    double acc_rec_ms_ = 0.0;
    uint64_t acc_submits_ = 0;
    uint64_t acc_passes_ = 0;
    uint64_t acc_ub_updates_ = 0;
    uint64_t acc_occ_reports_ = 0;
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
    uint64_t next_ticket_ = 1;
    uint64_t completed_ticket_ = 0;
    uint64_t submit_epoch_ = 1;
    bool skip_missing_shaders_ = false;
    std::unordered_set<std::string> missing_shader_keys_;
    std::unordered_set<uint64_t> missing_programs_;

    // Memory pools keyed by storage_addr (for O(log N) range lookup) + pool_guest_addr index
    std::map<uint64_t, PoolEntry> pools_by_storage_;
    PoolEntry *mru_pool_ = nullptr;
    std::unordered_map<uint64_t, uint64_t> pool_guest_to_storage_;

    std::unordered_map<uint64_t, BoundProgram> programs_;
    std::unordered_map<TextureKey, CachedTexture, TextureKeyHash> textures_;
    std::unordered_map<RenderPassKey, VkRenderPass, RenderPassKeyHash> render_passes_;
    std::unordered_map<FramebufferKey, VkFramebuffer, FramebufferKeyHash> framebuffers_;
    std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> graphics_pipelines_;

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
    };
    std::vector<PendingUbUpdate> pending_ub_updates_;
    std::vector<uint8_t> pending_ub_data_;
    std::unordered_map<uint64_t, std::vector<size_t>> ub_updates_by_page_;
    std::unordered_map<uint64_t, UbSnapEntry> ub_snap_cache_;
    uint64_t ub_shadow_gen_ = 1;
    uint32_t pending_unflushed_ubs_ = 0;

    // Active render-target & dynamic viewport/scissor state
    std::array<CachedTexture *, 8> active_color_{};
    std::array<VkImageView, 8> active_color_views_{};
    std::array<VkFormat, 8> active_color_formats_{};
    uint32_t active_color_count_ = 0;
    CachedTexture *active_depth_ = nullptr;
    VkImageView active_depth_view_ = VK_NULL_HANDLE;
    VkFormat active_depth_format_ = VK_FORMAT_UNDEFINED;
    bool active_depth_read_only_ = false;
    uint8_t active_color_general_mask_ = 0;
    uint32_t active_rt_samples_ = 1;
    VkExtent2D active_rt_extent_{1280, 720};
    VkRenderPass active_render_pass_ = VK_NULL_HANDLE;
    uint64_t active_render_pass_hash_ = 0;
    VkPipeline last_bound_pipe_ = VK_NULL_HANDLE;
    bool in_render_pass_ = false;
    bool occ_enabled_ = false;
    bool occ_active_ = false;
    uint32_t occ_cur_query_ = 0;
    std::vector<uint32_t> occ_pending_queries_;

    // Active compute dispatch dimensions for CbufDriver0 (DMSH_C0_DISPATCH)
    std::array<uint32_t, 3> dispatch_dim_{1, 1, 1};
    VkBuffer dispatch_ind_buf_ = VK_NULL_HANDLE;
    VkDeviceSize dispatch_ind_off_ = 0;
    std::unordered_map<uint64_t, uint32_t> addr_tex_count_;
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
    bool dyn_vp_dirty_ = true;
    float dyn_blend_color_[4]{};
    float dyn_depth_bias_[3]{};
    uint32_t dyn_stencil_cmp_[2]{};
    uint32_t dyn_stencil_wr_[2]{};
    uint32_t dyn_stencil_ref_[2]{};
    float dyn_line_width_ = 1.0f;
    std::string dump_frame_path_;

    // Offscreen readback buffer & 60 fps pacer
    BufferAlloc readback_;
    std::vector<uint8_t> last_frame_rgba_;
    uint32_t last_frame_w_ = 0, last_frame_h_ = 0;
    std::chrono::steady_clock::time_point last_present_{};
    EngineStats stats_{};
};

} // namespace nvk
