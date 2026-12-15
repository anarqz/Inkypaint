// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t format, stream, offset; } pc_nvn_vertex_attribute;
typedef struct { uint32_t stride, divisor; } pc_nvn_vertex_stream;

enum { PC_NVN_ATTRIBUTES = 32, PC_NVN_STREAMS = 16 };
typedef struct {
    pc_nvn_vertex_attribute attributes[PC_NVN_ATTRIBUTES];
    pc_nvn_vertex_stream streams[PC_NVN_STREAMS];
} pc_nvn_vertex_state;

typedef struct {
    VkVertexInputAttributeDescription attributes[PC_NVN_ATTRIBUTES];
    VkVertexInputBindingDescription bindings[PC_NVN_STREAMS];
    VkVertexInputBindingDivisorDescriptionEXT divisors[PC_NVN_STREAMS];
    VkPipelineVertexInputDivisorStateCreateInfoEXT divisor_info;
    VkPipelineVertexInputStateCreateInfo info;
} pc_vk_vertex_input;

// Fast O(1) NVN vertex format -> exact Vulkan VkFormat lookup (VK_FORMAT_UNDEFINED if unsupported/inexact).
VkFormat pc_nvn_vertex_format(uint32_t nvn_format);

// max_divisor is 1 unless the Vulkan device enabled vertex attribute divisors.
// The pipeline create info points into the caller's output storage.
const char *pc_nvn_vertex_input(VkPhysicalDevice gpu, const pc_nvn_vertex_state *state,
                                uint32_t max_divisor, pc_vk_vertex_input *output);

#ifdef __cplusplus
}
#endif
