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
    static constexpr uint32_t FramesInFlight = 3;
    static constexpr VkDeviceSize StagingRingBytes = 64 * 1024 * 1024; // 64 MiB per frame slot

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
    };

    struct PoolEntry {
        uint64_t pool_guest_addr = 0;
        uint64_t storage_addr = 0;
        uint64_t size = 0;
        uint32_t flags = 0;
        uint64_t last_sync_epoch = 0;
        bool uses_explicit_flush = false;
        BufferAlloc gpu;
    };

    struct FrameSlot {
        VkCommandPool cmd_pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorPool desc_pool = VK_NULL_HANDLE;
        std::vector<VkDescriptorPool> overflow_desc_pools;
        BufferAlloc staging;
        VkDeviceSize staging_cursor = 0;
        uint64_t fence_ticket = 0;
        std::unordered_map<uint64_t, VkDescriptorSet> descriptor_cache;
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

    struct CachedTexture {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat vk_format = VK_FORMAT_UNDEFINED;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        uint32_t width = 0, height = 0, depth = 1, levels = 1, layers = 1;
        uint32_t nvn_format = 0;
        uint64_t guest_address = 0;
        uint64_t serial = 0;
        bool uploaded = false;
    };

    struct RenderPassKey {
        uint32_t color_count = 0;
        std::array<VkFormat, 8> color_formats{};
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        uint32_t samples = 1;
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
    void transition_image(VkCommandBuffer cmd, CachedTexture &tex, VkImageLayout new_layout);
    VkRenderPass get_or_create_render_pass(const RenderPassKey &key);
    VkFramebuffer get_or_create_framebuffer(const FramebufferKey &key);
    const char *ensure_render_pass(VkCommandBuffer cmd);
    void end_render_pass(VkCommandBuffer cmd);
    void apply_viewport_and_scissor(VkCommandBuffer cmd);
    const char *bind_descriptors_for_layout(VkCommandBuffer cmd, VkPipelineBindPoint bind_point,
                                            const ProgramLayout &layout, const BoundProgram &prog);

    // Replay callbacks (invoked from pc_nvn_replay under mutex_)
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
    const char *cb_signal_event(uint64_t addr, uint32_t mode, uint32_t val);
    const char *cb_report_counter(uint64_t type, uint64_t addr);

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
    float max_anisotropy_ = 1.0f;
    uint32_t max_vertex_divisor_ = 1;
    uint32_t max_vertex_bindings_ = 16;

    ShaderLibrary shader_lib_;
    SamplerCache sampler_cache_;
    BufferAlloc dummy_ubo_;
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

    // Active render-target & dynamic viewport/scissor state
    std::array<CachedTexture *, 8> active_color_{};
    uint32_t active_color_count_ = 0;
    CachedTexture *active_depth_ = nullptr;
    VkExtent2D active_rt_extent_{1280, 720};
    VkRenderPass active_render_pass_ = VK_NULL_HANDLE;
    uint64_t active_render_pass_hash_ = 0;
    bool in_render_pass_ = false;

    float vp_x_ = 0, vp_y_ = 0, vp_w_ = 1280, vp_h_ = 720;
    float depth_near_ = 0.0f, depth_far_ = 1.0f;
    bool vp_custom_ = false;
    VkRect2D scissor_{{0, 0}, {1280, 720}};
    bool scissor_custom_ = false;

    // Offscreen readback buffer & 60 fps pacer
    BufferAlloc readback_;
    std::vector<uint8_t> last_frame_rgba_;
    uint32_t last_frame_w_ = 0, last_frame_h_ = 0;
    std::chrono::steady_clock::time_point last_present_{};
    EngineStats stats_{};
};

} // namespace nvk
