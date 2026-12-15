// SPDX-License-Identifier: GPL-3.0-or-later
#include "pipeline_state.h"

#include "nvn.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <iostream>
#include <vector>

namespace nvk {

VkBlendFactor blend_factor(uint32_t f) {
    switch (f) {
    case NVN_BLEND_FUNC_ZERO: return VK_BLEND_FACTOR_ZERO;
    case NVN_BLEND_FUNC_ONE: return VK_BLEND_FACTOR_ONE;
    case NVN_BLEND_FUNC_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case NVN_BLEND_FUNC_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
    case NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case NVN_BLEND_FUNC_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
    case NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case NVN_BLEND_FUNC_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case NVN_BLEND_FUNC_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case NVN_BLEND_FUNC_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case NVN_BLEND_FUNC_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp blend_op(uint32_t eq) {
    switch (eq) {
    case NVN_BLEND_EQUATION_ADD: return VK_BLEND_OP_ADD;
    case NVN_BLEND_EQUATION_SUB: return VK_BLEND_OP_SUBTRACT;
    case NVN_BLEND_EQUATION_REVERSE_SUB: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case NVN_BLEND_EQUATION_MIN: return VK_BLEND_OP_MIN;
    case NVN_BLEND_EQUATION_MAX: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

VkLogicOp logic_op(uint32_t op) {
    switch (op) {
    case NVN_LOGIC_OP_CLEAR: return VK_LOGIC_OP_CLEAR;
    case NVN_LOGIC_OP_AND: return VK_LOGIC_OP_AND;
    case NVN_LOGIC_OP_AND_REVERSE: return VK_LOGIC_OP_AND_REVERSE;
    case NVN_LOGIC_OP_COPY: return VK_LOGIC_OP_COPY;
    case NVN_LOGIC_OP_AND_INVERTED: return VK_LOGIC_OP_AND_INVERTED;
    case NVN_LOGIC_OP_NOOP: return VK_LOGIC_OP_NO_OP;
    case NVN_LOGIC_OP_XOR: return VK_LOGIC_OP_XOR;
    case NVN_LOGIC_OP_OR: return VK_LOGIC_OP_OR;
    case NVN_LOGIC_OP_NOR: return VK_LOGIC_OP_NOR;
    case NVN_LOGIC_OP_EQUIV: return VK_LOGIC_OP_EQUIVALENT;
    case NVN_LOGIC_OP_INVERT: return VK_LOGIC_OP_INVERT;
    case NVN_LOGIC_OP_OR_REVERSE: return VK_LOGIC_OP_OR_REVERSE;
    case NVN_LOGIC_OP_COPY_INVERTED: return VK_LOGIC_OP_COPY_INVERTED;
    case NVN_LOGIC_OP_OR_INVERTED: return VK_LOGIC_OP_OR_INVERTED;
    case NVN_LOGIC_OP_NAND: return VK_LOGIC_OP_NAND;
    case NVN_LOGIC_OP_SET: return VK_LOGIC_OP_SET;
    default: return VK_LOGIC_OP_COPY;
    }
}

VkCompareOp compare_op(uint32_t fn) {
    switch (fn) {
    case NVN_DEPTH_FUNC_NEVER: return VK_COMPARE_OP_NEVER;
    case NVN_DEPTH_FUNC_LESS: return VK_COMPARE_OP_LESS;
    case NVN_DEPTH_FUNC_EQUAL: return VK_COMPARE_OP_EQUAL;
    case NVN_DEPTH_FUNC_LEQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case NVN_DEPTH_FUNC_GREATER: return VK_COMPARE_OP_GREATER;
    case NVN_DEPTH_FUNC_NOTEQUAL: return VK_COMPARE_OP_NOT_EQUAL;
    case NVN_DEPTH_FUNC_GEQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case NVN_DEPTH_FUNC_ALWAYS: return VK_COMPARE_OP_ALWAYS;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

VkStencilOp stencil_op(uint32_t op) {
    switch (op) {
    case NVN_STENCIL_OP_KEEP: return VK_STENCIL_OP_KEEP;
    case NVN_STENCIL_OP_ZERO: return VK_STENCIL_OP_ZERO;
    case NVN_STENCIL_OP_REPLACE: return VK_STENCIL_OP_REPLACE;
    case NVN_STENCIL_OP_INCR: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case NVN_STENCIL_OP_DECR: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case NVN_STENCIL_OP_INVERT: return VK_STENCIL_OP_INVERT;
    case NVN_STENCIL_OP_INCR_WRAP: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case NVN_STENCIL_OP_DECR_WRAP: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}

VkCullModeFlags cull_mode(uint32_t face) {
    switch (face) {
    case NVN_FACE_FRONT: return VK_CULL_MODE_FRONT_BIT;
    case NVN_FACE_BACK: return VK_CULL_MODE_BACK_BIT;
    case NVN_FACE_FRONT_AND_BACK: return VK_CULL_MODE_FRONT_AND_BACK;
    default: return VK_CULL_MODE_NONE;
    }
}

VkFrontFace front_face(uint32_t front, bool y_flip) {
    (void)y_flip;
    // Both LOWER_LEFT and UPPER_LEFT use a negative-height Vulkan viewport so NVN clip +Y
    // always maps up and screen-space polygon winding matches NVN directly.
    return (front == NVN_FRONT_FACE_CW) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

VkPolygonMode polygon_mode(uint32_t mode) {
    switch (mode) {
    case NVN_POLYGON_MODE_POINT: return VK_POLYGON_MODE_POINT;
    case NVN_POLYGON_MODE_LINE: return VK_POLYGON_MODE_LINE;
    default: return VK_POLYGON_MODE_FILL;
    }
}

VkSampleCountFlagBits sample_count(uint32_t samples) {
    switch (samples) {
    case 2: return VK_SAMPLE_COUNT_2_BIT;
    case 4: return VK_SAMPLE_COUNT_4_BIT;
    case 8: return VK_SAMPLE_COUNT_8_BIT;
    case 16: return VK_SAMPLE_COUNT_16_BIT;
    default: return VK_SAMPLE_COUNT_1_BIT;
    }
}

void GraphicsPipelineLibraries::destroy(VkDevice device) {
    std::lock_guard lock(mutex);
    for (auto &cache : parts) {
        for (auto &[key, pipeline] : cache)
            vkDestroyPipeline(device, pipeline, nullptr);
        cache.clear();
    }
}

static VkResult link_graphics_libraries(VkDevice device, VkPipelineCache cache, const PipelineKey &key,
                                        const VkGraphicsPipelineCreateInfo &full,
                                        const DynamicStateCaps &dyn_caps,
                                        GraphicsPipelineLibraries &libraries, VkPipeline *out,
                                        VkPipelineCreationFeedback *feedback) {
    constexpr VkGraphicsPipelineLibraryFlagBitsEXT subsets[] = {
        VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT,
        VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT,
        VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT,
        VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT,
    };
    std::array<std::vector<VkDynamicState>, 4> dyn_lists;
    // Subset 0: Vertex Input Interface
    if (dyn_caps.eds1) dyn_lists[0].push_back(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT);
    if (dyn_caps.eds2) dyn_lists[0].push_back(VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE_EXT);
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    if (dyn_caps.vertex_input_dynamic) dyn_lists[0].push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_EXT);
#endif
    // Subset 1: Pre-Rasterization Shaders
    dyn_lists[1] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                    VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_LINE_WIDTH};
    if (dyn_caps.eds1) {
        dyn_lists[1].push_back(VK_DYNAMIC_STATE_CULL_MODE_EXT);
        dyn_lists[1].push_back(VK_DYNAMIC_STATE_FRONT_FACE_EXT);
    }
    if (dyn_caps.eds2) {
        dyn_lists[1].push_back(VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE_EXT);
        dyn_lists[1].push_back(VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT);
    }
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    if (dyn_caps.eds3_depth_clamp) dyn_lists[1].push_back(VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT);
    if (dyn_caps.eds3_polygon_mode) dyn_lists[1].push_back(VK_DYNAMIC_STATE_POLYGON_MODE_EXT);
    if (dyn_caps.eds3_depth_clip_neg_one) dyn_lists[1].push_back(VK_DYNAMIC_STATE_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE_EXT);
#endif
    // Subset 2: Fragment Shader
    dyn_lists[2] = {VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                    VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    if (dyn_caps.eds1 && key.has_depth) {
        dyn_lists[2].push_back(VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT);
        dyn_lists[2].push_back(VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT);
        dyn_lists[2].push_back(VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT);
        dyn_lists[2].push_back(VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT);
        dyn_lists[2].push_back(VK_DYNAMIC_STATE_STENCIL_OP_EXT);
    }
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    if (dyn_caps.eds3_alpha_to_coverage) dyn_lists[2].push_back(VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT);
#endif
    // Subset 3: Fragment Output Interface
    dyn_lists[3] = {VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    if (dyn_caps.eds2_logic_op) dyn_lists[3].push_back(VK_DYNAMIC_STATE_LOGIC_OP_EXT);
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    // Alpha-to-coverage belongs to the fragment shader subset's multisample state
    // (VkGraphicsPipelineCreateInfo-Input-06632), and a dynamic state may name one subset only.
    if (dyn_caps.eds3_logic_op_enable) dyn_lists[3].push_back(VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT);
    if (key.color_attachments > 0) {
        if (dyn_caps.eds3_color_blend_enable) dyn_lists[3].push_back(VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT);
        if (dyn_caps.eds3_color_blend_equation) dyn_lists[3].push_back(VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT);
        if (dyn_caps.eds3_color_write_mask) dyn_lists[3].push_back(VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT);
    }
#endif

    std::array<VkPipeline, 4> parts{};
    bool created_part = false;
    for (size_t i = 0; i < parts.size(); ++i) {
        PipelineKey part_key;
        std::memset(&part_key, 0, sizeof part_key);
        VkGraphicsPipelineLibraryCreateInfoEXT subset{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
        subset.flags = subsets[i];
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = static_cast<uint32_t>(dyn_lists[i].size());
        dynamic.pDynamicStates = dyn_lists[i].empty() ? nullptr : dyn_lists[i].data();
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &subset};
        info.flags = full.flags | VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
        info.pDynamicState = dyn_lists[i].empty() ? nullptr : &dynamic;
        if (i != 0) {
            part_key.render_pass_hash = key.render_pass_hash;
            info.renderPass = full.renderPass;
        }
        switch (i) {
        case 0:
            part_key.vertex = key.vertex;
            part_key.primitive = key.primitive;
            part_key.prim_restart = key.prim_restart;
            info.pInputAssemblyState = full.pInputAssemblyState;
            info.pVertexInputState = full.pVertexInputState;
            break;
        case 1:
            std::copy_n(key.shader_modules.begin(), 4, part_key.shader_modules.begin());
            part_key.layout = key.layout;
            part_key.y_flip = key.y_flip;
            part_key.depth_minus_one = key.depth_minus_one;
            part_key.depth_clamp = key.depth_clamp;
            part_key.polygon = key.polygon;
            part_key.patch_size = key.patch_size;
            info.layout = full.layout;
            info.stageCount = full.stageCount - 1;
            info.pStages = full.pStages;
            info.pViewportState = full.pViewportState;
            info.pRasterizationState = full.pRasterizationState;
            info.pTessellationState = full.pTessellationState;
            break;
        case 2:
            part_key.shader_modules[4] = key.shader_modules[4];
            part_key.layout = key.layout;
            part_key.has_depth = key.has_depth;
            part_key.depth_stencil = key.depth_stencil;
            part_key.rp_samples = key.rp_samples;
            part_key.multisample = key.multisample;
            info.layout = full.layout;
            info.stageCount = 1;
            info.pStages = full.pStages + full.stageCount - 1;
            info.pDepthStencilState = full.pDepthStencilState;
            info.pMultisampleState = full.pMultisampleState;
            break;
        case 3:
            part_key.color_attachments = key.color_attachments;
            part_key.rp_samples = key.rp_samples;
            part_key.multisample = key.multisample;
            part_key.color = key.color;
            part_key.channels = key.channels;
            part_key.frag_out_map = key.frag_out_map;
            part_key.integer_targets = key.integer_targets;
            std::copy(std::begin(key.blend), std::end(key.blend), part_key.blend);
            info.pColorBlendState = full.pColorBlendState;
            info.pMultisampleState = full.pMultisampleState;
            break;
        }
        {
            std::lock_guard lock(libraries.mutex);
            auto &part_cache = libraries.parts[i];
            if (const auto it = part_cache.find(part_key); it != part_cache.end()) {
                parts[i] = it->second;
                continue;
            }
        }
        VkPipeline created_pipe = VK_NULL_HANDLE;
        const VkResult result = vkCreateGraphicsPipelines(device, cache, 1, &info, nullptr, &created_pipe);
        if (result != VK_SUCCESS) return result;
        {
            std::lock_guard lock(libraries.mutex);
            auto [it, inserted] = libraries.parts[i].emplace(part_key, created_pipe);
            parts[i] = it->second;
            if (!inserted) vkDestroyPipeline(device, created_pipe, nullptr);
            else created_part = true;
        }
    }

    VkPipelineLibraryCreateInfoKHR link{VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, full.pNext};
    link.libraryCount = static_cast<uint32_t>(parts.size());
    link.pLibraries = parts.data();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &link};
    info.flags = full.flags;
    info.layout = full.layout;
    info.renderPass = full.renderPass;
    const VkResult result = vkCreateGraphicsPipelines(device, cache, 1, &info, nullptr, out);
    if (feedback && created_part && !full.flags)
        feedback->flags &= ~VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT;
    return result;
}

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
    GraphicsPipelineLibraries *libraries) {
    if (!gpu || !device || !render_pass || !layout || !stages || !stage_count || !out_pipeline)
        return "Missing Vulkan graphics pipeline inputs";

    pc_vk_vertex_input vertex_input{};
    if (!dyn_caps.vertex_input_dynamic) {
        if (const char *err = pc_nvn_vertex_input(gpu, &key.vertex, max_vertex_divisor, &vertex_input))
            return err;
    }

    const auto topo = nvk::topology(key.primitive);
    if (!topo.supported)
        return "Unsupported NVN primitive topology";

    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = topo.topo;
    // Vulkan forbids primitiveRestartEnable on list topologies unless extended.
    const bool list_topo =
        topo.topo == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ||
        topo.topo == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
        topo.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
        topo.topo == VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY ||
        topo.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY ||
        topo.topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    assembly.primitiveRestartEnable = (key.prim_restart && !list_topo) ? VK_TRUE : VK_FALSE;

    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
#ifdef VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME
    VkPipelineViewportDepthClipControlCreateInfoEXT depth_clip{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT};
    if (supports_depth_clip_control && key.depth_minus_one && !dyn_caps.eds3_depth_clip_neg_one) {
        depth_clip.negativeOneToOne = VK_TRUE;
        viewport.pNext = &depth_clip;
    }
#else
    (void)supports_depth_clip_control;
#endif

    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.depthClampEnable = (key.depth_clamp && supports_depth_clamp) ? VK_TRUE : VK_FALSE;
    raster.rasterizerDiscardEnable = key.rasterizer_discard ? VK_TRUE : VK_FALSE;
    const auto pm = polygon_mode(key.polygon.mode);
    raster.polygonMode = supports_fill_non_solid ? pm : VK_POLYGON_MODE_FILL;
    raster.cullMode = cull_mode(key.polygon.cull);
    raster.frontFace = front_face(key.polygon.front, key.y_flip != 0);
    raster.depthBiasEnable = key.polygon.offset_en ? VK_TRUE : VK_FALSE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    const uint32_t rp_s = key.rp_samples ? key.rp_samples : 1u;
    ms.rasterizationSamples = sample_count(rp_s);
    ms.alphaToCoverageEnable = key.multisample.a2c ? VK_TRUE : VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = (key.has_depth && key.depth_stencil.dt) ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = (key.has_depth && key.depth_stencil.dw) ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = compare_op(key.depth_stencil.df);
    ds.stencilTestEnable = (key.has_depth && key.depth_stencil.st) ? VK_TRUE : VK_FALSE;
    ds.front.failOp = stencil_op(key.depth_stencil.fail_f);
    ds.front.passOp = stencil_op(key.depth_stencil.zpass_f);
    ds.front.depthFailOp = stencil_op(key.depth_stencil.zfail_f);
    ds.front.compareOp = compare_op(key.depth_stencil.sf_f);
    ds.front.compareMask = 0xffu;
    ds.front.writeMask = 0xffu;
    ds.back.failOp = stencil_op(key.depth_stencil.fail_b);
    ds.back.passOp = stencil_op(key.depth_stencil.zpass_b);
    ds.back.depthFailOp = stencil_op(key.depth_stencil.zfail_b);
    ds.back.compareOp = compare_op(key.depth_stencil.sf_b);
    ds.back.compareMask = 0xffu;
    ds.back.writeMask = 0xffu;

    const uint32_t rt_count = std::min<uint32_t>(key.color_attachments, 8);
    std::array<VkPipelineColorBlendAttachmentState, 8> attachments{};
    for (uint32_t i = 0; i < rt_count; ++i) {
        auto &att = attachments[i];
        const auto &b = key.blend[i];
        att.blendEnable = ((key.color.blend_en >> i) & 1u) && !(key.integer_targets & (3u << (i * 2))) ? VK_TRUE : VK_FALSE;
        att.srcColorBlendFactor = blend_factor(b.src_rgb);
        att.dstColorBlendFactor = blend_factor(b.dst_rgb);
        att.colorBlendOp = blend_op(b.eq_rgb);
        att.srcAlphaBlendFactor = blend_factor(b.src_a);
        att.dstAlphaBlendFactor = blend_factor(b.dst_a);
        att.alphaBlendOp = blend_op(b.eq_a);
        uint32_t m = (key.channels.mask >> (4 * i)) & 0xfu;
        if (key.frag_out_map != 0)
            m &= (key.frag_out_map >> (4 * i)) & 0xfu;
        att.colorWriteMask =
            ((m & 1u) ? VK_COLOR_COMPONENT_R_BIT : 0u) |
            ((m & 2u) ? VK_COLOR_COMPONENT_G_BIT : 0u) |
            ((m & 4u) ? VK_COLOR_COMPONENT_B_BIT : 0u) |
            ((m & 8u) ? VK_COLOR_COMPONENT_A_BIT : 0u);
    }

    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.logicOpEnable = (supports_logic_op && key.color.logic_op != NVN_LOGIC_OP_COPY) ? VK_TRUE : VK_FALSE;
    blend.logicOp = logic_op(key.color.logic_op);
    blend.attachmentCount = rt_count;
    blend.pAttachments = attachments.data();

    std::vector<VkDynamicState> dynamic_states = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_DEPTH_BIAS,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_LINE_WIDTH,
    };
    if (dyn_caps.eds1) {
        dynamic_states.push_back(VK_DYNAMIC_STATE_CULL_MODE_EXT);
        dynamic_states.push_back(VK_DYNAMIC_STATE_FRONT_FACE_EXT);
        dynamic_states.push_back(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT);
        if (key.has_depth) {
            dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT);
            dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT);
            dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT);
            dynamic_states.push_back(VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT);
            dynamic_states.push_back(VK_DYNAMIC_STATE_STENCIL_OP_EXT);
        }
    }
    if (dyn_caps.eds2) {
        dynamic_states.push_back(VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE_EXT);
        dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT);
        dynamic_states.push_back(VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE_EXT);
    }
    if (dyn_caps.eds2_logic_op) dynamic_states.push_back(VK_DYNAMIC_STATE_LOGIC_OP_EXT);
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    if (dyn_caps.eds3_depth_clamp) dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT);
    if (dyn_caps.eds3_polygon_mode) dynamic_states.push_back(VK_DYNAMIC_STATE_POLYGON_MODE_EXT);
    if (dyn_caps.eds3_alpha_to_coverage) dynamic_states.push_back(VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT);
    if (dyn_caps.eds3_logic_op_enable) dynamic_states.push_back(VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT);
    if (key.color_attachments > 0) {
        if (dyn_caps.eds3_color_blend_enable) dynamic_states.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT);
        if (dyn_caps.eds3_color_blend_equation) dynamic_states.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT);
        if (dyn_caps.eds3_color_write_mask) dynamic_states.push_back(VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT);
    }
    if (dyn_caps.eds3_depth_clip_neg_one) dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE_EXT);
#endif
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    if (dyn_caps.vertex_input_dynamic) dynamic_states.push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_EXT);
#endif
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<uint32_t>(dynamic_states.size());
    dynamic.pDynamicStates = dynamic_states.data();

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.flags = flags | key.feedback_flags;
    VkPipelineCreationFeedbackCreateInfo feedback_info{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    if (feedback) {
        feedback_info.pPipelineCreationFeedback = feedback;
        info.pNext = &feedback_info;
    }
    info.stageCount = stage_count;
    info.pStages = stages;
    info.pVertexInputState = dyn_caps.vertex_input_dynamic ? nullptr : &vertex_input.info;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = key.has_depth ? &ds : nullptr;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    info.renderPass = render_pass;

    const bool use_libraries = libraries && !key.rasterizer_discard && stage_count >= 2 &&
                               stages[stage_count - 1].stage == VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkResult res = use_libraries ? link_graphics_libraries(device, cache, key, info, dyn_caps, *libraries, out_pipeline, feedback)
                                       : vkCreateGraphicsPipelines(device, cache, 1, &info, nullptr, out_pipeline);
    if (res == VK_PIPELINE_COMPILE_REQUIRED && (flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT))
        return nullptr;
    if (res != VK_SUCCESS) {
        // A failed creation names its VkResult and the state that decides compatibility, so a
        // driver that refuses a pipeline says which one and why instead of only "failed".
        static std::atomic<uint32_t> reported{0};
        if (reported.fetch_add(1, std::memory_order_relaxed) < 8) {
            std::cerr << "[RED] vkCreateGraphicsPipelines returned " << int(res)
                      << " libs=" << use_libraries << " stages=" << int(stage_count)
                      << " prim=" << key.primitive << " rp_samples=" << key.rp_samples
                      << " color_count=" << key.color_attachments << " depth=" << key.has_depth
                      << " discard=" << key.rasterizer_discard << " frag_out=0x" << std::hex
                      << key.frag_out_map << " int_targets=0x" << key.integer_targets
                      << " rp=0x" << key.render_pass_hash << std::dec;
            for (uint32_t i = 0; i < stage_count; ++i)
                std::cerr << " stage" << i << "=0x" << std::hex << stages[i].stage << std::dec
                          << (stages[i].module != VK_NULL_HANDLE ? "(set)" : "(null)");
            std::cerr << '\n';
        }
        return "vkCreateGraphicsPipelines failed";
    }
    return nullptr;
}

} // namespace nvk
