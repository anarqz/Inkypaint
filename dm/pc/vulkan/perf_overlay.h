// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vulkan/vulkan.h>

namespace nvk {

struct PerfSample {
    double frame_ms = 0.0;
    double gpu_ms = 0.0;
    double rec_ms = 0.0;
    double wait_ms = 0.0;
    uint32_t draws = 0;
    uint32_t passes = 0;
    uint32_t ubs = 0;
    uint64_t pipelines = 0;
    uint32_t src_w = 0;
    uint32_t src_h = 0;
    uint32_t target_fps = 60;
};

// Zero-dependency Vulkan performance overlay (FPS, frametime stats, GPU/REC/WAIT timings,
// draws/passes/UBOs/pipelines, and a 180-frame color-coded rolling frametime + GPU/REC graph).
// Allocates lazily only when enabled; blits cleanly onto swapchain_images_[img_idx] right
// after the game blit with <0.03 ms CPU cost and zero shaders/render passes.
class PerfOverlay {
public:
    static constexpr uint32_t kWidth = 360;
    static constexpr uint32_t kHeight = 148;
    static constexpr uint32_t kRingSlots = 4;
    static constexpr size_t kHistory = 180; // 3 seconds at 60 FPS

    PerfOverlay() = default;
    ~PerfOverlay() = default;

    PerfOverlay(const PerfOverlay &) = delete;
    PerfOverlay &operator=(const PerfOverlay &) = delete;

    void push_sample(const PerfSample &sample);

    // Lazily creates Vulkan image + staging buffer if needed, rasterizes the latest HUD frame,
    // and blits it onto dst_image (which must be in VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL).
    // Leaves dst_image in VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL.
    void record_blit(VkPhysicalDevice gpu, VkDevice device, VkCommandBuffer cmd,
                     VkImage dst_image, VkExtent2D dst_extent, const std::string &device_name);

    // The same card with a few lines of text instead of the HUD (letters without case, as the HUD's font), below
    // the HUD's place when that is taken.
    void record_notice(VkPhysicalDevice gpu, VkDevice device, VkCommandBuffer cmd, VkImage dst_image,
                       VkExtent2D dst_extent, const std::string &text, bool below_hud);

    void destroy(VkDevice device);

private:
    // Copies the next slot's pixels, which the caller has drawn, onto dst_image: the first `height` rows, `top` rows
    // down.
    void blit_card(VkCommandBuffer cmd, VkImage dst_image, VkExtent2D dst_extent, uint32_t height, uint32_t top);
    static uint32_t render_notice(uint32_t *rgba, const std::string &text);
    bool ensure_resources(VkPhysicalDevice gpu, VkDevice device);
    void render_pixels(uint32_t *rgba, const std::string &device_name) const;

    VkImage image_ = VK_NULL_HANDLE;
    VkDeviceMemory image_mem_ = VK_NULL_HANDLE;
    VkBuffer staging_buf_ = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem_ = VK_NULL_HANDLE;
    uint32_t *staging_mapped_ = nullptr;
    uint32_t ring_idx_ = 0;
    bool initialized_ = false;
    bool init_failed_ = false;

    std::array<float, kHistory> frame_hist_{};
    std::array<float, kHistory> gpu_hist_{};
    std::array<float, kHistory> rec_hist_{};
    size_t hist_cursor_ = 0;
    size_t hist_count_ = 0;
    double ema_frame_ms_ = 0.0;
    double ema_gpu_ms_ = 0.0;
    double ema_rec_ms_ = 0.0;
    double ema_wait_ms_ = 0.0;
    PerfSample latest_{};
};

} // namespace nvk
