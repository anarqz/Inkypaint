// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <span>
#include <vulkan/vulkan.h>

namespace nvk {

// Return native Vulkan ASTC format for NVN formats 0x79..0x94, or VK_FORMAT_UNDEFINED.
VkFormat astc_native_vk_format(uint32_t nvn_format, bool &out_srgb);

// Decode a single 16-byte 2D LDR ASTC block of footprint (bw x bh) into an
// RGBA8 pixel block (bw * bh * 4 bytes, row-major).
void decode_astc_block_2d(const uint8_t block[16], uint32_t bw, uint32_t bh,
                          bool srgb, uint8_t *out_rgba);

// Decode a full 2D image of linear-order ASTC blocks into tightly packed RGBA8 pixels.
bool decode_astc_image_2d(std::span<const uint8_t> blocks, uint32_t width, uint32_t height,
                          uint32_t bw, uint32_t bh, bool srgb, std::span<uint8_t> out_rgba);

} // namespace nvk
