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
    uint32_t prim_restart_enable;
    uint32_t prim_restart_index;
    uint32_t depth_clamp_enable;
    uint32_t rasterizer_discard;
    float alpha_ref;
    int32_t patch_size;
    int32_t render_enable;
    float blend_color[4];
    float depth_bias_factor, depth_bias_units, depth_bias_clamp;
    float line_width;
    float point_size;
    uint32_t stencil_compare_mask[2];
    uint32_t stencil_write_mask[2];
    uint32_t stencil_ref[2];
    uint32_t vertex_gen;
    uint32_t state_gen;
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

    // Extended callbacks for full NVN replay (optional; NULL keeps probe behavior).
    const char *(*set_render_targets)(void *context, VkCommandBuffer commands,
                                      const p_set_rt *rt, const uint8_t *snaps, size_t snap_bytes);
    const char *(*clear_color)(void *context, VkCommandBuffer commands, const p_clear_color *clear);
    const char *(*clear_depth_stencil)(void *context, VkCommandBuffer commands, const p_clear_ds *clear);
    const char *(*set_viewports)(void *context, VkCommandBuffer commands, const p_viewports *viewports);
    const char *(*set_scissor)(void *context, VkCommandBuffer commands, const p_scissor *scissor);
    const char *(*set_depth_range)(void *context, VkCommandBuffer commands, const p_depth_range *range);
    const char *(*bind_ubo)(void *context, VkCommandBuffer commands, int32_t stage, int32_t index,
                            uint64_t addr, uint64_t size);
    const char *(*bind_ssbo)(void *context, VkCommandBuffer commands, int32_t stage, int32_t index,
                             uint64_t addr, uint64_t size);
    const char *(*bind_handles)(void *context, VkCommandBuffer commands, uint32_t op,
                                const p_bind_handles *handles);
    const char *(*set_pool)(void *context, uint32_t op, uint64_t pool_addr);
    const char *(*update_ub)(void *context, VkCommandBuffer commands, uint64_t dst_addr,
                             const void *data, uint64_t size);
    const char *(*copy_b2b)(void *context, VkCommandBuffer commands, uint64_t src, uint64_t dst, uint64_t size);
    const char *(*copy_b2t)(void *context, VkCommandBuffer commands, const p_copy_b2t *copy,
                            const void *tex_snap, const p_copy_strides *strides);
    const char *(*copy_t2b)(void *context, VkCommandBuffer commands, const p_copy_b2t *copy,
                            const void *tex_snap, const p_copy_strides *strides);
    const char *(*copy_t2t)(void *context, VkCommandBuffer commands, const p_copy_t2t *copy,
                            const void *src_snap, const void *dst_snap);
    const char *(*clear_buffer)(void *context, VkCommandBuffer commands, const p_clear_buf *clear);
    const char *(*clear_texture)(void *context, VkCommandBuffer commands, const p_clear_tex *clear,
                                 const void *tex_snap);
    const char *(*dispatch_compute)(void *context, VkCommandBuffer commands, const p_dispatch *dispatch);
    const char *(*barrier)(void *context, VkCommandBuffer commands, int32_t bits);
    const char *(*signal_event)(void *context, VkCommandBuffer commands, uint64_t addr, uint32_t mode, uint32_t value);
    const char *(*wait_event)(void *context, VkCommandBuffer commands, uint64_t addr, uint32_t mode, uint32_t value);
    const char *(*reset_counter)(void *context, VkCommandBuffer commands, uint64_t type);
    const char *(*report_counter)(void *context, VkCommandBuffer commands, uint64_t type, uint64_t addr);
    const char *(*fence_sync)(void *context, VkCommandBuffer commands, uint64_t sync_addr);
    const char *(*wait_sync)(void *context, VkCommandBuffer commands, uint64_t sync_addr);
    const char *(*draw_texture)(void *context, VkCommandBuffer commands, const p_draw_tex *draw_tex);
    // Names every replayed record, so a fault inside a driver's recording path names the NVN
    // operation that reached it (optional; NULL keeps the probe path quiet).
    void (*trace_op)(void *context, uint32_t op, uint32_t size);
    // Optional: accumulates the time the driver spends inside the draw calls themselves (ns), so the
    // recorder profile can separate a driver's draw cost from the host's own preparation.
    uint64_t *draw_emit_ns;
    uint64_t *draw_emit_count;
    const char *(*ensure_draw_pass)(void *context, VkCommandBuffer commands);
    const char *(*prepare_indices)(void *context, int32_t prim, int32_t itype, uint64_t ibuf,
                                   int32_t count, int32_t first,
                                   uint32_t prim_restart_en, uint32_t prim_restart_idx,
                                   pc_nvn_buffer *out_buf, VkIndexType *out_type, uint32_t *out_count);
    uint32_t (*read_u32)(void *context, uint64_t address);
    int (*eval_render_cond)(void *context, int32_t mode, uint64_t addr);
    VkCommandBuffer (*maybe_split)(void *context, VkCommandBuffer commands, int *out_rebind_vb_ib);
} pc_nvn_replay_state;

// Sentinel returned by prepare_draw to silently skip a draw (e.g. missing optional shader).
extern const char PC_NVN_SKIP_DRAW[];

// Record into an active render pass (probe mode) or lazily managed passes (engine mode).
// The stream uses the canonical in-process NVN format ending in OP_END.
const char *pc_nvn_replay(VkCommandBuffer commands, const void *records, size_t size,
                          VkExtent2D extent, const pc_nvn_replay_state *state);

size_t pc_nvn_probe_stream(void *output, size_t capacity, uint32_t primitive,
                           const void *program, uint64_t vertices, uint32_t vertex_bytes,
                           uint64_t indices, uint64_t indirect);

#ifdef __cplusplus
}
#endif
