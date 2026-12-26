// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>
#include <vulkan/vulkan.h>

#include "overlay_shm.h"

namespace nvk {

// The game's side of the in-game overlay (dm/pc/overlay/overlay_shm.h). The
// launcher renders the overlay and publishes frames into shared memory; this
// maps that memory, draws the newest frame over the presented image, and sends
// the window's input to the launcher while the overlay is open.
//
// Without INKYPAINT_OVERLAY_SHM, or when the file does not match the protocol,
// every call is a no-op. The class knows nothing about GLFW: the engine passes
// GLFW key codes and window coordinates through and owns mouse capture.
//
// Threads: the input calls (push_*, update_pad, set_visible, take_*) run on the
// window thread; publish_state and record run on the present thread.
class GameOverlay {
public:
    using Clock = std::chrono::steady_clock;

    GameOverlay() = default;
    ~GameOverlay();
    GameOverlay(const GameOverlay &) = delete;
    GameOverlay &operator=(const GameOverlay &) = delete;

    // Maps the file named by INKYPAINT_OVERLAY_SHM. Safe to call once at startup.
    void init();
    bool enabled() const { return hdr_ != nullptr; }
    bool visible() const { return hdr_ && hdr_->visible.load(std::memory_order_relaxed) != 0; }
    // True while the launcher's heartbeat is recent, so an opened overlay will
    // have something drawing it; a dead launcher must never leave a blank overlay.
    bool launcher_alive() const;
    void set_visible(bool v);

    // Launcher requests, cleared when taken. take_perf_request: 0 none, 1 off, 2 on.
    bool take_close_request();
    uint32_t take_perf_request();

    // The overlay frame's size in pixels (the newest published frame, or the view size).
    void frame_size(float &w, float &h) const;

    // Input to the launcher; x, y are overlay frame pixels.
    void push_key(int glfw_key, bool down, int mods);
    void push_char(uint32_t codepoint);
    void push_mouse_move(float x, float y);
    void push_mouse_button(int button, bool down, float x, float y);
    void push_wheel(float notches, float x, float y);
    // Turns a controller's state (Npad bit layout, sticks) into Nav events with
    // key repeat on the directions. Call every input poll while visible.
    void update_pad(uint64_t buttons, int32_t lx, int32_t ly, Clock::time_point now);

    // Per present: heartbeat, view size and the perf HUD's state for the launcher.
    void publish_state(uint32_t view_w, uint32_t view_h, bool perf_hud);

    // True when the next record() must reallocate the overlay image for a new
    // frame size. The image may still be read by presents in flight, so the
    // engine drains the device first and passes may_realloc. It happens when
    // the window (and so the launcher's frame) changes size, not per frame.
    bool wants_realloc() const;

    // Records the overlay over dst_image (in TRANSFER_DST_OPTIMAL, and left in it),
    // when it is open or showing a toast and a frame was published. `slot`
    // names the present slot whose command buffer `cmd` is: the caller waited
    // for that slot's previous submission, so its staging buffer is free.
    void record(VkPhysicalDevice gpu, VkDevice device, VkCommandBuffer cmd, uint32_t slot, bool may_realloc,
                VkImage dst_image, uint32_t image_index, uint32_t image_count,
                VkFormat format, VkExtent2D extent);

    // The swapchain's images are gone: drop the views and framebuffers on them.
    // The caller has waited for the device to go idle.
    void on_swapchain_destroyed(VkDevice device);
    // Releases every Vulkan object (after the device went idle) and the mapping.
    void destroy(VkDevice device);

private:
    void push(const inky_overlay::InputEvent &e);
    void push_nav(uint32_t code, bool down);
    bool ensure_pipeline(VkDevice device, VkFormat format);
    bool ensure_image(VkPhysicalDevice gpu, VkDevice device, uint32_t w, uint32_t h);
    bool ensure_staging(VkPhysicalDevice gpu, VkDevice device, uint32_t slot, VkDeviceSize bytes);
    void destroy_frame_resources(VkDevice device);
    void unmap();

    inky_overlay::Header *hdr_ = nullptr;
    void *map_base_ = nullptr;
#ifdef _WIN32
    void *map_handle_ = nullptr;
#endif
    std::mutex ring_mutex_;

    // Controller edge and repeat state (window thread).
    uint64_t prev_buttons_ = 0;
    struct DirRepeat {
        bool held = false;
        Clock::time_point next{};
    };
    DirRepeat dirs_[4]{};

    // Vulkan objects. The pipeline depends on the swapchain format, the views
    // and framebuffers on its images, the image and staging on the frame size.
    VkFormat pipe_format_ = VK_FORMAT_UNDEFINED;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet desc_set_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    bool pipeline_failed_ = false;

    struct Target {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;
        VkExtent2D extent{};
    };
    std::vector<Target> targets_;

    uint32_t tex_w_ = 0, tex_h_ = 0;
    VkImage tex_ = VK_NULL_HANDLE;
    VkDeviceMemory tex_mem_ = VK_NULL_HANDLE;
    VkImageView tex_view_ = VK_NULL_HANDLE;
    bool tex_valid_ = false;          // the image holds a frame (in SHADER_READ_ONLY_OPTIMAL)
    uint64_t uploaded_seq_ = ~0ull;
    // One staging buffer per present slot: a slot's copy may still be in flight
    // while the next slot uploads, and each slot's own fence is waited before reuse.
    struct Staging {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        uint8_t *ptr = nullptr;
        VkDeviceSize size = 0;
    };
    std::vector<Staging> staging_;
};

} // namespace nvk
