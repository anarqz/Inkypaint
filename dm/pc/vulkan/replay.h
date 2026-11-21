// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "nvn_obj.h"
#include "vertex_input.h"

#ifdef __cplusplus
extern "C" {
#endif

// Resolve only a registered guest GPU range. available is the contiguous byte
// count starting at offset. Return zero for an unmapped address.
typedef struct {
    VkBuffer buffer;
    VkDeviceSize offset, available;
} pc_nvn_buffer;
typedef struct {
    pc_nvn_vertex_state vertex;
    blend_st blend[8];
    color_st color;
    chmask_st channels;
    ms_st multisample;
    poly_st polygon;
    ds_st depth_stencil;
} pc_nvn_pipeline_state;

void pc_nvn_pipeline_defaults(pc_nvn_pipeline_state *pipeline);

typedef struct {
    void *context;
    void (*resolve)(void *context, uint64_t address, VkBufferUsageFlags usage, pc_nvn_buffer *result);
    // program is the backend's opaque NVN program identity. Bind its graphics
    // pipeline and any required descriptors or return a diagnostic.
    const char *(*bind_program)(void *context, VkCommandBuffer commands, const void *program, int32_t stages);
    uint32_t primitive;
    uint32_t vertex_bindings;
    // Queue state survives across submissions that change only some slots.
    pc_nvn_pipeline_state *pipeline;
    const char *(*prepare_draw)(void *context, VkCommandBuffer commands, uint32_t primitive,
                                const pc_nvn_pipeline_state *pipeline);
} pc_nvn_replay_state;

// Record into an active render pass with one color attachment. The stream uses
// the canonical in-process NVN format. The caller synchronizes GPU writes to
// indirect argument buffers and enables drawIndirectFirstInstance if needed.
// A rejected stream must not be submitted.
const char *pc_nvn_replay(VkCommandBuffer commands, const void *records, size_t size,
                         VkExtent2D extent, const pc_nvn_replay_state *state);

size_t pc_nvn_probe_stream(void *output, size_t capacity, uint32_t primitive,
                           const void *program, uint64_t vertices, uint32_t vertex_bytes,
                           uint64_t indices, uint64_t indirect);

#ifdef __cplusplus
}
#endif
