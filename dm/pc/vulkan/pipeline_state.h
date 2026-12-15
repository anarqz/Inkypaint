// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "replay.h"
#include "topology.h"
#include "vertex_input.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vulkan/vulkan.h>

namespace nvk {

struct PipelineKey {
    std::array<VkShaderModule, 5> shader_modules{};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    uint64_t render_pass_hash = 0;
    uint32_t primitive = 0;
    uint32_t color_attachments = 1;
    uint32_t has_depth = 0;
    uint32_t rp_samples = 1;
    uint32_t y_flip = 0;
    uint32_t depth_minus_one = 0;
    uint32_t prim_restart = 0;
    uint32_t depth_clamp = 0;
    uint32_t rasterizer_discard = 0;
    uint32_t patch_size = 3;
    uint32_t frag_out_map = 0;
    uint32_t integer_targets = 0; // Two bits per attachment: 1 unsigned, 2 signed.
    VkPipelineCreateFlags feedback_flags = 0;
    blend_st blend[8]{};
    color_st color{};
    chmask_st channels{};
    ms_st multisample{};
    poly_st polygon{};
    ds_st depth_stencil{};
    // Keep vertex state last so dynamic-vertex-input GPUs can skip zeroing it per draw.
    pc_nvn_vertex_state vertex{};

    bool operator==(const PipelineKey &other) const noexcept {
        return std::memcmp(this, &other, sizeof *this) == 0;
    }
};

struct PipelineKeyHash {
    size_t operator()(const PipelineKey &key) const noexcept {
        return hash_bytes(key, sizeof key);
    }

    static size_t hash_bytes(const PipelineKey &key, size_t length) noexcept {
        const auto *bytes = reinterpret_cast<const uint8_t *>(&key);
        uint64_t h = 14695981039346656037ull;
        size_t i = 0;
        for (; i + 8 <= length; i += 8) {
            uint64_t w = 0;
            std::memcpy(&w, bytes + i, 8);
            h ^= w;
            h *= 0x9e3779b97f4a7c15ull;
            h ^= (h >> 30);
        }
        for (; i < length; ++i) {
            h ^= bytes[i];
            h *= 1099511628211ull;
        }
        return static_cast<size_t>(h);
    }
};

VkBlendFactor blend_factor(uint32_t nvn_func);
VkBlendOp blend_op(uint32_t nvn_eq);
VkLogicOp logic_op(uint32_t nvn_op);
VkCompareOp compare_op(uint32_t nvn_func);
VkStencilOp stencil_op(uint32_t nvn_op);
VkCullModeFlags cull_mode(uint32_t nvn_face);
VkFrontFace front_face(uint32_t nvn_front, bool y_flip);
VkPolygonMode polygon_mode(uint32_t nvn_mode);
VkSampleCountFlagBits sample_count(uint32_t nvn_samples);

struct DynamicStateCaps {
    bool eds1 = false;
    bool eds1_topo_unrestricted = false;
    bool eds2 = false;
    bool eds2_logic_op = false;
    bool eds3_depth_clamp = false;
    bool eds3_polygon_mode = false;
    bool eds3_alpha_to_coverage = false;
    bool eds3_logic_op_enable = false;
    bool eds3_color_blend_enable = false;
    bool eds3_color_blend_equation = false;
    bool eds3_color_write_mask = false;
    bool eds3_depth_clip_neg_one = false;
    bool vertex_input_dynamic = false;
};

struct GraphicsPipelineLibraries {
    std::mutex mutex;
    std::array<std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash>, 4> parts;
    void destroy(VkDevice device);
};

// Build a complete Vulkan graphics pipeline from NVN state, using extended dynamic state
// (EDS1/2/3 when supported) to collapse cull/depth/stencil/blend/rasterizer permutations
// and minimize first-time shader compilation stutter.
const char *create_graphics_pipeline(
    VkPhysicalDevice gpu,
    VkDevice device,
    VkPipelineCache cache,
    VkRenderPass render_pass,
    VkPipelineLayout layout,
    const VkPipelineShaderStageCreateInfo *stages,
    uint32_t stage_count,
    const PipelineKey &key,
    uint32_t max_vertex_divisor,
    bool supports_logic_op,
    bool supports_depth_clamp,
    bool supports_fill_non_solid,
    bool supports_depth_clip_control,
    const DynamicStateCaps &dyn_caps,
    VkPipeline *out_pipeline,
    VkPipelineCreationFeedback *feedback,
    VkPipelineCreateFlags flags,
    GraphicsPipelineLibraries *libraries = nullptr);

} // namespace nvk
