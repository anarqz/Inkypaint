// SPDX-License-Identifier: GPL-3.0-or-later
#include "perf_overlay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nvk {
namespace {

constexpr uint32_t rgba8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) noexcept {
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

// Compact 5x7 ASCII bitmap font (32..95, uppercase + digits + punctuation; lowercase maps to upper).
// Each glyph is 7 rows; bit 4 is leftmost pixel, bit 0 is rightmost pixel.
const uint8_t *glyph_rows(char ch) noexcept {
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    static constexpr uint8_t kBlank[7] = {0, 0, 0, 0, 0, 0, 0};
    switch (ch) {
    case ' ': return kBlank;
    case '0': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e}; return g; }
    case '1': { static constexpr uint8_t g[7] = {0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e}; return g; }
    case '2': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1f}; return g; }
    case '3': { static constexpr uint8_t g[7] = {0x1e, 0x01, 0x01, 0x0e, 0x01, 0x01, 0x1e}; return g; }
    case '4': { static constexpr uint8_t g[7] = {0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02}; return g; }
    case '5': { static constexpr uint8_t g[7] = {0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e}; return g; }
    case '6': { static constexpr uint8_t g[7] = {0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e}; return g; }
    case '7': { static constexpr uint8_t g[7] = {0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}; return g; }
    case '8': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e}; return g; }
    case '9': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c}; return g; }
    case 'A': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}; return g; }
    case 'B': { static constexpr uint8_t g[7] = {0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e}; return g; }
    case 'C': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e}; return g; }
    case 'D': { static constexpr uint8_t g[7] = {0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c}; return g; }
    case 'E': { static constexpr uint8_t g[7] = {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}; return g; }
    case 'F': { static constexpr uint8_t g[7] = {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10}; return g; }
    case 'G': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f}; return g; }
    case 'H': { static constexpr uint8_t g[7] = {0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}; return g; }
    case 'I': { static constexpr uint8_t g[7] = {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}; return g; }
    case 'J': { static constexpr uint8_t g[7] = {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0c}; return g; }
    case 'K': { static constexpr uint8_t g[7] = {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}; return g; }
    case 'L': { static constexpr uint8_t g[7] = {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f}; return g; }
    case 'M': { static constexpr uint8_t g[7] = {0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11}; return g; }
    case 'N': { static constexpr uint8_t g[7] = {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}; return g; }
    case 'O': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}; return g; }
    case 'P': { static constexpr uint8_t g[7] = {0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10}; return g; }
    case 'Q': { static constexpr uint8_t g[7] = {0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d}; return g; }
    case 'R': { static constexpr uint8_t g[7] = {0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11}; return g; }
    case 'S': { static constexpr uint8_t g[7] = {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e}; return g; }
    case 'T': { static constexpr uint8_t g[7] = {0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}; return g; }
    case 'U': { static constexpr uint8_t g[7] = {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}; return g; }
    case 'V': { static constexpr uint8_t g[7] = {0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04}; return g; }
    case 'W': { static constexpr uint8_t g[7] = {0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11}; return g; }
    case 'X': { static constexpr uint8_t g[7] = {0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11}; return g; }
    case 'Y': { static constexpr uint8_t g[7] = {0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04}; return g; }
    case 'Z': { static constexpr uint8_t g[7] = {0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f}; return g; }
    case '.': { static constexpr uint8_t g[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c}; return g; }
    case ',': { static constexpr uint8_t g[7] = {0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08}; return g; }
    case ':': { static constexpr uint8_t g[7] = {0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x0c, 0x00}; return g; }
    case '/': { static constexpr uint8_t g[7] = {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}; return g; }
    case '-': { static constexpr uint8_t g[7] = {0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00}; return g; }
    case '+': { static constexpr uint8_t g[7] = {0x00, 0x04, 0x04, 0x1f, 0x04, 0x04, 0x00}; return g; }
    case '%': { static constexpr uint8_t g[7] = {0x19, 0x1a, 0x02, 0x04, 0x08, 0x0b, 0x13}; return g; }
    case '(': { static constexpr uint8_t g[7] = {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}; return g; }
    case ')': { static constexpr uint8_t g[7] = {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}; return g; }
    case '[': { static constexpr uint8_t g[7] = {0x0e, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0e}; return g; }
    case ']': { static constexpr uint8_t g[7] = {0x0e, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0e}; return g; }
    case '|': { static constexpr uint8_t g[7] = {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}; return g; }
    case '_': { static constexpr uint8_t g[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f}; return g; }
    default:  return kBlank;
    }
}

uint32_t find_mem_type(VkPhysicalDevice gpu, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(gpu, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
            return i;
    }
    return UINT32_MAX;
}

} // namespace

void PerfOverlay::push_sample(const PerfSample &sample) {
    latest_ = sample;
    const float fms = static_cast<float>(std::clamp(sample.frame_ms, 0.0, 200.0));
    const float gms = static_cast<float>(std::clamp(sample.gpu_ms, 0.0, 200.0));
    const float rms = static_cast<float>(std::clamp(sample.rec_ms, 0.0, 200.0));
    if (fms > 0.0f) {
        frame_hist_[hist_cursor_] = fms;
        gpu_hist_[hist_cursor_] = gms;
        rec_hist_[hist_cursor_] = rms;
        hist_cursor_ = (hist_cursor_ + 1) % kHistory;
        if (hist_count_ < kHistory) ++hist_count_;

        constexpr double kAlpha = 0.08;
        if (ema_frame_ms_ <= 0.0) {
            ema_frame_ms_ = sample.frame_ms;
            ema_gpu_ms_ = sample.gpu_ms;
            ema_rec_ms_ = sample.rec_ms;
            ema_wait_ms_ = sample.wait_ms;
        } else {
            ema_frame_ms_ += kAlpha * (sample.frame_ms - ema_frame_ms_);
            ema_gpu_ms_ += kAlpha * (sample.gpu_ms - ema_gpu_ms_);
            ema_rec_ms_ += kAlpha * (sample.rec_ms - ema_rec_ms_);
            ema_wait_ms_ += kAlpha * (sample.wait_ms - ema_wait_ms_);
        }
    }
}

bool PerfOverlay::ensure_resources(VkPhysicalDevice gpu, VkDevice device) {
    if (initialized_) return true;
    if (init_failed_ || !gpu || !device) return false;

    const VkDeviceSize slot_bytes = VkDeviceSize(kWidth) * VkDeviceSize(kHeight) * 4u;
    const VkDeviceSize buf_bytes = slot_bytes * kRingSlots;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = buf_bytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device, &bi, nullptr, &staging_buf_) != VK_SUCCESS) {
        init_failed_ = true;
        return false;
    }
    VkMemoryRequirements breq{};
    vkGetBufferMemoryRequirements(device, staging_buf_, &breq);
    const uint32_t bmem_type = find_mem_type(
        gpu, breq.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (bmem_type == UINT32_MAX) {
        destroy(device);
        init_failed_ = true;
        return false;
    }
    VkMemoryAllocateInfo bai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    bai.allocationSize = breq.size;
    bai.memoryTypeIndex = bmem_type;
    void *mapped = nullptr;
    if (vkAllocateMemory(device, &bai, nullptr, &staging_mem_) != VK_SUCCESS ||
        vkBindBufferMemory(device, staging_buf_, staging_mem_, 0) != VK_SUCCESS ||
        vkMapMemory(device, staging_mem_, 0, buf_bytes, 0, &mapped) != VK_SUCCESS) {
        destroy(device);
        init_failed_ = true;
        return false;
    }
    staging_mapped_ = static_cast<uint32_t *>(mapped);

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {kWidth, kHeight, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &ii, nullptr, &image_) != VK_SUCCESS) {
        destroy(device);
        init_failed_ = true;
        return false;
    }
    VkMemoryRequirements ireq{};
    vkGetImageMemoryRequirements(device, image_, &ireq);
    const uint32_t imem_type = find_mem_type(gpu, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (imem_type == UINT32_MAX) {
        destroy(device);
        init_failed_ = true;
        return false;
    }
    VkMemoryAllocateInfo iai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    iai.allocationSize = ireq.size;
    iai.memoryTypeIndex = imem_type;
    if (vkAllocateMemory(device, &iai, nullptr, &image_mem_) != VK_SUCCESS ||
        vkBindImageMemory(device, image_, image_mem_, 0) != VK_SUCCESS) {
        destroy(device);
        init_failed_ = true;
        return false;
    }
    initialized_ = true;
    return true;
}

void PerfOverlay::render_pixels(uint32_t *rgba, const std::string &device_name) const {
    constexpr uint32_t kBg = rgba8(16, 17, 26, 255);
    constexpr uint32_t kBorder = rgba8(56, 62, 88, 255);
    constexpr uint32_t kWellBg = rgba8(10, 11, 18, 255);
    constexpr uint32_t kWellBorder = rgba8(42, 46, 66, 255);
    constexpr uint32_t kLime = rgba8(200, 255, 46, 255);
    constexpr uint32_t kLimeDim = rgba8(58, 92, 24, 255);
    constexpr uint32_t kAmber = rgba8(255, 188, 46, 255);
    constexpr uint32_t kAmberDim = rgba8(105, 74, 20, 255);
    constexpr uint32_t kRed = rgba8(255, 74, 110, 255);
    constexpr uint32_t kRedDim = rgba8(108, 28, 48, 255);
    constexpr uint32_t kCyan = rgba8(56, 224, 255, 255);
    constexpr uint32_t kMagenta = rgba8(255, 72, 168, 255);
    constexpr uint32_t kWhite = rgba8(236, 240, 250, 255);
    constexpr uint32_t kMuted = rgba8(152, 162, 190, 255);
    constexpr uint32_t kRef60 = rgba8(48, 110, 62, 255);
    constexpr uint32_t kRef30 = rgba8(110, 44, 58, 255);

    auto fill_rect = [&](int x0, int y0, int w, int h, uint32_t col) {
        const int rx0 = std::max(0, x0);
        const int ry0 = std::max(0, y0);
        const int rx1 = std::min<int>(kWidth, x0 + w);
        const int ry1 = std::min<int>(kHeight, y0 + h);
        for (int y = ry0; y < ry1; ++y) {
            uint32_t *row = rgba + size_t(y) * kWidth;
            for (int x = rx0; x < rx1; ++x) row[x] = col;
        }
    };
    auto draw_text = [&](int x, int y, const char *str, uint32_t col, int scale = 1) {
        int cx = x;
        for (const char *p = str; *p; ++p) {
            const uint8_t *rows = glyph_rows(*p);
            for (int r = 0; r < 7; ++r) {
                const uint8_t bits = rows[r];
                if (!bits) continue;
                for (int c = 0; c < 5; ++c) {
                    if (bits & (1u << (4 - c)))
                        fill_rect(cx + c * scale, y + r * scale, scale, scale, col);
                }
            }
            cx += 6 * scale;
        }
    };

    // Card background + outer border + Splatoon lime/magenta accent strip at top.
    fill_rect(0, 0, kWidth, kHeight, kBg);
    fill_rect(0, 0, kWidth, 1, kBorder);
    fill_rect(0, kHeight - 1, kWidth, 1, kBorder);
    fill_rect(0, 0, 1, kHeight, kBorder);
    fill_rect(kWidth - 1, 0, 1, kHeight, kBorder);
    fill_rect(1, 1, kWidth / 2 - 1, 2, kLime);
    fill_rect(kWidth / 2, 1, kWidth - kWidth / 2 - 1, 2, kMagenta);

    // Compute smoothed FPS + recent peak frametime.
    const double avg_ms = ema_frame_ms_ > 0.01 ? ema_frame_ms_ : latest_.frame_ms;
    const double fps = avg_ms > 0.01 ? std::min(999.9, 1000.0 / avg_ms) : 0.0;
    float max_ms = 0.0f;
    const size_t n = std::min<size_t>(hist_count_, 120);
    for (size_t i = 0; i < n; ++i) {
        const size_t idx = (hist_cursor_ + kHistory - 1 - i) % kHistory;
        if (frame_hist_[idx] > max_ms) max_ms = frame_hist_[idx];
    }

    const uint32_t fps_col = (fps >= 57.5) ? kLime : (fps >= 45.0 ? kAmber : kRed);
    const uint32_t max_col = (max_ms <= 17.5f) ? kLime : (max_ms <= 22.0f ? kAmber : kRed);

    // Row 1: Large FPS + frametime + recent peak.
    char buf[96];
    std::snprintf(buf, sizeof buf, "%5.1f FPS", fps);
    draw_text(10, 10, buf, fps_col, 2);

    std::snprintf(buf, sizeof buf, "%5.1f MS", avg_ms);
    draw_text(136, 10, buf, kWhite, 1);
    std::snprintf(buf, sizeof buf, "MAX %4.1f MS", double(max_ms));
    draw_text(136, 19, buf, max_col, 1);

    // Mini legend on top-right
    fill_rect(256, 12, 5, 5, kCyan);
    draw_text(264, 10, "GPU", kMuted, 1);
    fill_rect(294, 12, 5, 5, kMagenta);
    draw_text(302, 10, "REC", kMuted, 1);
    draw_text(256, 19, "F3 TOGGLE", kMuted, 1);

    // Divider
    fill_rect(10, 30, kWidth - 20, 1, kWellBorder);

    // Row 2: GPU / REC / WAIT breakdown
    std::snprintf(buf, sizeof buf, "GPU %4.1fMS", ema_gpu_ms_);
    draw_text(10, 36, buf, kCyan, 1);
    std::snprintf(buf, sizeof buf, "REC %4.1fMS", ema_rec_ms_);
    draw_text(106, 36, buf, kMagenta, 1);
    std::snprintf(buf, sizeof buf, "WAIT %4.1fMS", ema_wait_ms_);
    draw_text(204, 36, buf, ema_wait_ms_ > 2.0 ? kAmber : kWhite, 1);

    // Row 3: Scene counters
    std::snprintf(buf, sizeof buf, "DRW %-4u  PAS %-3u  UBO %-4u  PIP %llu",
                  latest_.draws, latest_.passes, latest_.ubs,
                  static_cast<unsigned long long>(latest_.pipelines));
    draw_text(10, 48, buf, kWhite, 1);

    // Row 4: Resolution + GPU device name
    std::string gpu_short = device_name;
    if (gpu_short.size() > 38) gpu_short.resize(38);
    std::snprintf(buf, sizeof buf, "%ux%u  %s", latest_.src_w, latest_.src_h, gpu_short.c_str());
    draw_text(10, 60, buf, kMuted, 1);

    // Frametime graph well (bottom 72 px)
    constexpr int gx = 10;
    constexpr int gy = 73;
    constexpr int gw = kWidth - 20; // 340 px
    constexpr int gh = kHeight - gy - 8; // 67 px
    fill_rect(gx, gy, gw, gh, kWellBg);
    fill_rect(gx, gy, gw, 1, kWellBorder);
    fill_rect(gx, gy + gh - 1, gw, 1, kWellBorder);
    fill_rect(gx, gy, 1, gh, kWellBorder);
    fill_rect(gx + gw - 1, gy, 1, gh, kWellBorder);

    constexpr float kMaxGraphMs = 36.0f;
    auto ms_to_y = [&](float ms) -> int {
        const float norm = std::clamp(ms / kMaxGraphMs, 0.0f, 1.0f);
        return gy + gh - 2 - static_cast<int>(std::lround(norm * float(gh - 4)));
    };

    // Reference lines: 16.7 ms (60 FPS) & 33.3 ms (30 FPS)
    const int y60 = ms_to_y(16.67f);
    const int y30 = ms_to_y(33.33f);
    for (int x = gx + 2; x < gx + gw - 2; x += 4) {
        fill_rect(x, y60, 2, 1, kRef60);
        fill_rect(x, y30, 2, 1, kRef30);
    }

    // Plot 180 samples (each sample ~1.88 px wide, mapped cleanly across inner 336 px)
    if (hist_count_ > 0) {
        const int inner_x0 = gx + 2;
        const int inner_w = gw - 4;
        const int base_y = gy + gh - 2;
        const size_t oldest = (hist_cursor_ + kHistory - hist_count_) % kHistory;
        const size_t x_offset = kHistory - hist_count_;
        for (size_t s = 0; s < hist_count_; ++s) {
            const size_t idx = (oldest + s) % kHistory;
            const int sx0 = inner_x0 + static_cast<int>(((x_offset + s) * size_t(inner_w)) / kHistory);
            const int sx1 = inner_x0 + static_cast<int>(((x_offset + s + 1) * size_t(inner_w)) / kHistory);
            const int bw = std::max(1, sx1 - sx0);

            const float fms = frame_hist_[idx];
            const int fy = ms_to_y(fms);
            const uint32_t bar_fill = (fms <= 17.3f) ? kLimeDim : (fms <= 22.0f ? kAmberDim : kRedDim);
            const uint32_t bar_top = (fms <= 17.3f) ? kLime : (fms <= 22.0f ? kAmber : kRed);
            if (base_y > fy) fill_rect(sx0, fy + 1, bw, base_y - fy, bar_fill);
            fill_rect(sx0, fy, bw, 2, bar_top);

            const float rms = rec_hist_[idx];
            if (rms > 0.05f) fill_rect(sx0, ms_to_y(rms), bw, 1, kMagenta);

            const float gms = gpu_hist_[idx];
            if (gms > 0.05f) fill_rect(sx0, ms_to_y(gms), bw, 1, kCyan);
        }
    }

    // Compact reference labels on right inside graph well
    draw_text(gx + gw - 27, std::max(gy + 2, y30 - 3), "33.3", kRed, 1);
    draw_text(gx + gw - 27, std::max(gy + 2, y60 - 8), "16.7", kLime, 1);
}

void PerfOverlay::record_blit(VkPhysicalDevice gpu, VkDevice device, VkCommandBuffer cmd,
                              VkImage dst_image, VkExtent2D dst_extent, const std::string &device_name) {
    if (!cmd || !dst_image || dst_extent.width < 64 || dst_extent.height < 64) return;
    if (!ensure_resources(gpu, device)) return;
    render_pixels(staging_mapped_ + size_t(ring_idx_) * size_t(kWidth) * size_t(kHeight), device_name);
    blit_card(cmd, dst_image, dst_extent, kHeight, 0);
}

uint32_t PerfOverlay::render_notice(uint32_t *rgba, const std::string &text) {
    constexpr int kScale = 2, kPad = 12, kLine = 7 * kScale + 6;
    constexpr size_t kColumns = (kWidth - 2 * kPad) / (6 * kScale);
    constexpr size_t kLines = (kHeight - 2 * kPad) / kLine;
    // Words into lines; a word longer than a line is cut.
    std::array<std::string, kLines> lines;
    size_t line = 0;
    for (size_t at = 0; at < text.size() && line < kLines;) {
        const size_t end = std::min(text.find(' ', at), text.size());
        const std::string word = text.substr(at, std::min(end - at, kColumns));
        if (!lines[line].empty() && lines[line].size() + 1 + word.size() > kColumns && ++line == kLines) break;
        if (!lines[line].empty()) lines[line] += ' ';
        lines[line] += word;
        at = end + 1;
    }
    const uint32_t used = static_cast<uint32_t>(std::min(line + 1, kLines));
    const uint32_t height = 2 * kPad + used * kLine - 6;
    std::fill(rgba, rgba + size_t(kWidth) * height, rgba8(16, 17, 26, 255));
    std::fill(rgba, rgba + size_t(kWidth) * 2, rgba8(200, 255, 46, 255));
    for (uint32_t row = 0; row < used; ++row) {
        int x = kPad;
        for (const char ch : lines[row]) {
            const uint8_t *rows = glyph_rows(ch);
            for (int r = 0; r < 7 * kScale; ++r)
                for (int c = 0; c < 5 * kScale; ++c)
                    if (rows[r / kScale] & (1u << (4 - c / kScale)))
                        rgba[size_t(kPad + row * kLine + r) * kWidth + size_t(x + c)] = rgba8(236, 240, 250, 255);
            x += 6 * kScale;
        }
    }
    return height;
}

void PerfOverlay::record_notice(VkPhysicalDevice gpu, VkDevice device, VkCommandBuffer cmd, VkImage dst_image,
                                VkExtent2D dst_extent, const std::string &text, bool below_hud) {
    if (!cmd || !dst_image || dst_extent.width < 64 || dst_extent.height < 64) return;
    if (!ensure_resources(gpu, device)) return;
    const uint32_t height = render_notice(
        staging_mapped_ + size_t(ring_idx_) * size_t(kWidth) * size_t(kHeight), text);
    blit_card(cmd, dst_image, dst_extent, height, below_hud ? kHeight + 8 : 0);
}

void PerfOverlay::blit_card(VkCommandBuffer cmd, VkImage dst_image, VkExtent2D dst_extent, uint32_t height,
                            uint32_t top) {
    const uint32_t slot = ring_idx_;
    ring_idx_ = (ring_idx_ + 1u) % kRingSlots;
    const size_t slot_pixels = size_t(kWidth) * size_t(kHeight);

    // Transition overlay image UNDEFINED -> TRANSFER_DST, copy staging buffer, transition -> TRANSFER_SRC.
    VkImageMemoryBarrier to_dst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.image = image_;
    to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkBufferImageCopy copy{};
    copy.bufferOffset = VkDeviceSize(slot) * VkDeviceSize(slot_pixels) * 4u;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {kWidth, height, 1};
    vkCmdCopyBufferToImage(cmd, staging_buf_, image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier to_src{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_src.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_src.image = image_;
    to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_src.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    // Also serialize against the game blit already written to dst_image.
    VkImageMemoryBarrier dst_sync{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    dst_sync.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    dst_sync.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    dst_sync.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    dst_sync.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    dst_sync.image = dst_image;
    dst_sync.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    dst_sync.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    dst_sync.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    VkImageMemoryBarrier barriers[2] = {to_src, dst_sync};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 2, barriers);

    // Crisp integer scaling in top-left corner (1x up to 1200p, 2x at 1440p/4K).
    const int32_t scale = (dst_extent.height >= 1440 && dst_extent.width >= kWidth * 2 + 40) ? 2 : 1;
    const int32_t margin = 12 * scale;
    const int32_t dst_w = std::min<int32_t>(static_cast<int32_t>(kWidth) * scale,
                                            std::max<int32_t>(1, static_cast<int32_t>(dst_extent.width) - margin));
    const int32_t y = margin + static_cast<int32_t>(top) * scale;
    if (y >= static_cast<int32_t>(dst_extent.height)) return;
    const int32_t dst_h = std::min<int32_t>(static_cast<int32_t>(height) * scale,
                                            static_cast<int32_t>(dst_extent.height) - y);

    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0] = {0, 0, 0};
    blit.srcOffsets[1] = {static_cast<int32_t>(kWidth), static_cast<int32_t>(height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[0] = {margin, y, 0};
    blit.dstOffsets[1] = {margin + dst_w, y + dst_h, 1};
    vkCmdBlitImage(cmd, image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
}

void PerfOverlay::destroy(VkDevice device) {
    if (!device) return;
    if (staging_mapped_ && staging_mem_) vkUnmapMemory(device, staging_mem_);
    staging_mapped_ = nullptr;
    if (staging_buf_) vkDestroyBuffer(device, staging_buf_, nullptr);
    staging_buf_ = VK_NULL_HANDLE;
    if (staging_mem_) vkFreeMemory(device, staging_mem_, nullptr);
    staging_mem_ = VK_NULL_HANDLE;
    if (image_) vkDestroyImage(device, image_, nullptr);
    image_ = VK_NULL_HANDLE;
    if (image_mem_) vkFreeMemory(device, image_mem_, nullptr);
    image_mem_ = VK_NULL_HANDLE;
    initialized_ = false;
}

} // namespace nvk
