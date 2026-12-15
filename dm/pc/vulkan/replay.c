// SPDX-License-Identifier: MIT
#include "replay.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif
#include "../nvn_state.h"

const char PC_NVN_SKIP_DRAW[] = "skip-draw";

typedef struct {
    uint64_t vb_addr[16];
    uint64_t vb_size[16];
    VkBuffer vb_buf[16];
    VkDeviceSize vb_off[16];
    uint32_t vb_pending_mask;
    uint32_t vb_bound_mask;
    uint32_t vb_rebind_mask;
    VkBuffer ib_buf;
    VkDeviceSize ib_off;
    VkIndexType ib_type;
    int ib_valid;
} replay_bind_shadow;

static const char *bind_vertices(VkCommandBuffer commands, const pc_nvn_replay_state *state,
                                 replay_bind_shadow *shadow, uint32_t slot, uint64_t address, uint64_t size) {
    (void)commands;
    if (slot >= state->vertex_bindings || !state->resolve)
        return "Unsupported NVN vertex buffer binding";
    if (!size && !address) return NULL;
    if (!size) return "Unsupported NVN vertex buffer binding";
    if (slot < 16) {
        const uint32_t bit = 1u << slot;
        if ((shadow->vb_bound_mask & bit) && !(shadow->vb_pending_mask & bit) &&
            shadow->vb_addr[slot] == address && shadow->vb_size[slot] == size)
            return NULL;
        shadow->vb_addr[slot] = address;
        shadow->vb_size[slot] = size;
        shadow->vb_pending_mask |= bit;
        shadow->vb_bound_mask |= bit;
        return NULL;
    }
    pc_nvn_buffer resolved = {0};
    state->resolve(state->context, address, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &resolved);
    if (!resolved.buffer || size > resolved.available) return "Unmapped NVN vertex buffer range";
    vkCmdBindVertexBuffers(commands, slot, 1, &resolved.buffer, &resolved.offset);
    return NULL;
}

static inline uint32_t replay_ctz32(uint32_t v) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long idx = 0;
    _BitScanForward(&idx, v);
    return (uint32_t)idx;
#else
    return (uint32_t)__builtin_ctz(v);
#endif
}

static const char *flush_vertices(VkCommandBuffer commands, const pc_nvn_replay_state *state,
                                  replay_bind_shadow *shadow) {
    uint32_t dirty = shadow->vb_pending_mask | shadow->vb_rebind_mask;
    if (!dirty) return NULL;
    uint32_t emit_mask = shadow->vb_rebind_mask;
    uint32_t pending = shadow->vb_pending_mask;
    while (pending) {
        const uint32_t slot = replay_ctz32(pending);
        pending &= pending - 1u;
        pc_nvn_buffer resolved = {0};
        state->resolve(state->context, shadow->vb_addr[slot], VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &resolved);
        if (!resolved.buffer || shadow->vb_size[slot] > resolved.available)
            return "Unmapped NVN vertex buffer range";
        if (shadow->vb_buf[slot] != resolved.buffer || shadow->vb_off[slot] != resolved.offset) {
            shadow->vb_buf[slot] = resolved.buffer;
            shadow->vb_off[slot] = resolved.offset;
            emit_mask |= 1u << slot;
        }
    }
    shadow->vb_pending_mask = 0;
    shadow->vb_rebind_mask = 0;
    while (emit_mask) {
        const uint32_t first = replay_ctz32(emit_mask);
        uint32_t count = 1;
        while (first + count < 16 && (emit_mask & (1u << (first + count))) && shadow->vb_buf[first + count])
            ++count;
        if (shadow->vb_buf[first])
            vkCmdBindVertexBuffers(commands, first, count, &shadow->vb_buf[first], &shadow->vb_off[first]);
        emit_mask &= ~(((1u << count) - 1u) << first);
    }
    return NULL;
}

static void bind_indices_shadowed(VkCommandBuffer commands, replay_bind_shadow *shadow,
                                  VkBuffer buf, VkDeviceSize off, VkIndexType type) {
    if (shadow->ib_valid && shadow->ib_buf == buf && shadow->ib_off == off && shadow->ib_type == type)
        return;
    vkCmdBindIndexBuffer(commands, buf, off, type);
    shadow->ib_buf = buf;
    shadow->ib_off = off;
    shadow->ib_type = type;
    shadow->ib_valid = 1;
}

static pc_nvn_buffer resolve_indirect(const pc_nvn_replay_state *state, uint64_t address, uint32_t length) {
    pc_nvn_buffer buffer = {0};
    if (state->resolve)
        state->resolve(state->context, address, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &buffer);
    if (!buffer.buffer || buffer.offset % 4 || buffer.available < length) return (pc_nvn_buffer){0};
    return buffer;
}

static const char *record_vertex_state(pc_nvn_pipeline_state *pipeline, uint32_t op,
                                       const uint8_t *payload, size_t length) {
    int32_t first, count;
    if (!pipeline || length < 8) return "Missing NVN vertex layout";
    pc_nvn_vertex_state *vertex = &pipeline->vertex;
    memcpy(&first, payload, sizeof first);
    memcpy(&count, payload + 4, sizeof count);
    const int attributes = op == OP_BIND_VATTR;
    const int capacity = attributes ? PC_NVN_ATTRIBUTES : PC_NVN_STREAMS;
    const size_t stride = attributes ? sizeof(va_st) : sizeof(vs_st);
    if (first < 0 || first > capacity || count < 0 || count > capacity - first ||
        length != ((8 + stride * count + 7) & ~(size_t)7))
        return "Invalid NVN vertex layout bounds";
    payload += 8;
    int changed = 0;
    for (int32_t i = 0; i < count; ++i, payload += stride) {
        if (attributes) {
            va_st entry;
            memcpy(&entry, payload, sizeof entry);
            pc_nvn_vertex_attribute next = {entry.fmt, entry.stream, entry.offset};
            pc_nvn_vertex_attribute *dst = &vertex->attributes[first + i];
            if (dst->format != next.format || dst->stream != next.stream || dst->offset != next.offset) {
                *dst = next;
                changed = 1;
            }
        } else {
            vs_st entry;
            memcpy(&entry, payload, sizeof entry);
            pc_nvn_vertex_stream next = {entry.stride, entry.divisor};
            pc_nvn_vertex_stream *dst = &vertex->streams[first + i];
            if (dst->stride != next.stride || dst->divisor != next.divisor) {
                *dst = next;
                changed = 1;
            }
        }
    }
    if (changed) ++pipeline->vertex_gen;
    return NULL;
}

void pc_nvn_pipeline_defaults(pc_nvn_pipeline_state *pipeline) {
    memset(pipeline, 0, sizeof *pipeline);
    for (uint32_t i = 0; i < 8; ++i) pipeline->blend[i] = pc_nvn_default_blend(i);
    pipeline->color = pc_nvn_default_color();
    pipeline->channels = pc_nvn_default_channels();
    pipeline->multisample = pc_nvn_default_multisample();
    pipeline->polygon = pc_nvn_default_polygon();
    pipeline->depth_stencil = pc_nvn_default_depth_stencil();
    pipeline->render_enable = 1;
    pipeline->line_width = 1.0f;
    pipeline->point_size = 1.0f;
    pipeline->patch_size = 3;
    pipeline->stencil_compare_mask[0] = pipeline->stencil_compare_mask[1] = 0xffu;
    pipeline->stencil_write_mask[0] = pipeline->stencil_write_mask[1] = 0xffu;
    pipeline->vertex_gen = 1;
    pipeline->state_gen = 1;
}

static const char *record_pipeline_state(pc_nvn_pipeline_state *pipeline, const void *payload, size_t length) {
    p_bind_state bind = {0};
    const size_t prefix = offsetof(p_bind_state, bytes);
    if (!pipeline || length < prefix || length > ((sizeof bind + 7) & ~(size_t)7))
        return "Invalid NVN pipeline state record";
    memcpy(&bind, payload, length < sizeof bind ? length : sizeof bind);
    void *destination;
    size_t bytes;
    switch (bind.kind) {
    case 0: {
        blend_st blend;
        memcpy(&blend, bind.bytes, sizeof blend);
        destination = &pipeline->blend[blend.target];
        bytes = sizeof blend;
        break;
    }
    case 1: destination = &pipeline->color; bytes = sizeof pipeline->color; break;
    case 2: destination = &pipeline->channels; bytes = sizeof pipeline->channels; break;
    case 3: destination = &pipeline->multisample; bytes = sizeof pipeline->multisample; break;
    case 4: destination = &pipeline->polygon; bytes = sizeof pipeline->polygon; break;
    case 5: destination = &pipeline->depth_stencil; bytes = sizeof pipeline->depth_stencil; break;
    default: return "Unknown NVN pipeline state kind";
    }
    if (length != ((prefix + bytes + 7) & ~(size_t)7) && length != ((sizeof bind + 7) & ~(size_t)7))
        return "Invalid NVN pipeline state length";
    if (memcmp(destination, bind.bytes, bytes) != 0) {
        memcpy(destination, bind.bytes, bytes);
        ++pipeline->state_gen;
    }
    return NULL;
}

static uint64_t emit_clock_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER counter, frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    const uint64_t ticks = (uint64_t)counter.QuadPart;
    const uint64_t hz = (uint64_t)frequency.QuadPart;
    return ticks / hz * 1000000000ull + ticks % hz * 1000000000ull / hz;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static void emit_account(const pc_nvn_replay_state *state, uint64_t t0) {
    if (!state->draw_emit_ns) return;
    *state->draw_emit_ns += emit_clock_ns() - t0;
    if (state->draw_emit_count) ++*state->draw_emit_count;
}

static const char *prepare_draw(VkCommandBuffer commands, const pc_nvn_replay_state *state,
                                uint32_t primitive) {
    if (state->prepare_draw) return state->prepare_draw(state->context, commands, primitive, state->pipeline);
    if (state->ensure_draw_pass) {
        const char *err = state->ensure_draw_pass(state->context, commands);
        if (err) return err;
    }
    return primitive == state->primitive ? NULL : "Unsupported NVN draw for the bound pipeline";
}

static VkCommandBuffer maybe_split_cmd(VkCommandBuffer commands, const pc_nvn_replay_state *state,
                                       replay_bind_shadow *shadow) {
    if (!state->maybe_split) return commands;
    int rebind = 0;
    VkCommandBuffer next = state->maybe_split(state->context, commands, &rebind);
    if (rebind && next) {
        commands = next;
        shadow->vb_rebind_mask = shadow->vb_bound_mask;
        if (shadow->ib_valid && shadow->ib_buf)
            vkCmdBindIndexBuffer(commands, shadow->ib_buf, shadow->ib_off, shadow->ib_type);
    }
    return commands;
}

const char *pc_nvn_replay(VkCommandBuffer commands, const void *records, size_t size,
                          VkExtent2D extent, const pc_nvn_replay_state *state) {
    if (!records || !state) return "Missing NVN stream or replay state";
    replay_bind_shadow shadow;
    memset(&shadow, 0, sizeof shadow);
    const uint8_t *bytes = records;
    while (size >= sizeof(op_hdr)) {
        op_hdr header;
        memcpy(&header, bytes, sizeof header);
        if (header.size < sizeof header || header.size > size || header.size % 8)
            return "Invalid NVN record size";

        // Name the record before it is replayed: the crash breadcrumb reads these, and the engine's
        // recorder profile attributes its own time by opcode from the same hook.
        if (state->trace_op) state->trace_op(state->context, header.op, header.size);
        const uint8_t *payload = bytes + sizeof header;
        size_t length = header.size - sizeof header;
        switch (header.op) {
        case OP_END:
            return header.size == sizeof header && size == sizeof header ? NULL : "Invalid NVN end record";
        case OP_SET_RT: {
            const size_t base = (sizeof(p_set_rt) + 7) & ~(size_t)7;
            if (length < base) return "Invalid NVN render target record";
            p_set_rt rt;
            memcpy(&rt, payload, sizeof rt);
            if (state->set_render_targets) {
                const char *err = state->set_render_targets(state->context, commands, &rt,
                                                            payload + base, length - base);
                if (err) return err;
            }
            break;
        }
        case OP_CLEAR_COLOR: {
            p_clear_color clear;
            if (length != sizeof clear) return "Invalid NVN color clear";
            memcpy(&clear, payload, sizeof clear);
            if (state->pipeline && !state->pipeline->render_enable) break;
            if (state->clear_color) {
                const char *err = state->clear_color(state->context, commands, &clear);
                if (err) return err;
            } else {
                if (clear.index != 0 || clear.mask != 0xf)
                    return "NVN replay supports a full clear of color attachment zero";
                VkClearAttachment attachment = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT};
                memcpy(attachment.clearValue.color.float32, clear.rgba, sizeof clear.rgba);
                VkClearRect rect = {.rect = {.extent = extent}, .layerCount = 1};
                vkCmdClearAttachments(commands, 1, &attachment, 1, &rect);
            }
            break;
        }
        case OP_CLEAR_DS: {
            p_clear_ds clear;
            if (length != sizeof clear) return "Invalid NVN depth-stencil clear";
            memcpy(&clear, payload, sizeof clear);
            if (state->pipeline && !state->pipeline->render_enable) break;
            if (state->clear_depth_stencil) {
                const char *err = state->clear_depth_stencil(state->context, commands, &clear);
                if (err) return err;
            }
            break;
        }
        case OP_VIEWPORTS: {
            if (length < offsetof(p_viewports, v) + sizeof(float) * 6 || length > sizeof(p_viewports))
                return "Invalid NVN viewports record";
            p_viewports vp = {0};
            memcpy(&vp, payload, length);
            if (state->set_viewports) {
                const char *err = state->set_viewports(state->context, commands, &vp);
                if (err) return err;
            } else if (vp.n > 0 && vp.first == 0) {
                VkViewport v = {vp.v[0][0], vp.v[0][1], vp.v[0][2], vp.v[0][3], 0.0f, 1.0f};
                vkCmdSetViewport(commands, 0, 1, &v);
            }
            break;
        }
        case OP_SCISSOR: {
            p_scissor sc;
            if (length != sizeof sc) return "Invalid NVN scissor record";
            memcpy(&sc, payload, sizeof sc);
            if (state->set_scissor) {
                const char *err = state->set_scissor(state->context, commands, &sc);
                if (err) return err;
            } else if (sc.w >= 0 && sc.h >= 0) {
                VkRect2D rect = {
                    {sc.x < 0 ? 0 : sc.x, sc.y < 0 ? 0 : sc.y},
                    {(uint32_t)sc.w, (uint32_t)sc.h}
                };
                vkCmdSetScissor(commands, 0, 1, &rect);
            }
            break;
        }
        case OP_DEPTH_RANGE: {
            p_depth_range dr;
            if (length != sizeof dr) return "Invalid NVN depth range record";
            memcpy(&dr, payload, sizeof dr);
            if (state->set_depth_range) {
                const char *err = state->set_depth_range(state->context, commands, &dr);
                if (err) return err;
            }
            break;
        }
        case OP_DEPTH_CLAMP: {
            p_depth_clamp dc;
            if (length < sizeof dc) return "Invalid NVN depth clamp record";
            memcpy(&dc, payload, sizeof dc);
            if (state->pipeline) {
                const uint32_t next = dc.on ? 1u : 0u;
                if (state->pipeline->depth_clamp_enable != next) {
                    state->pipeline->depth_clamp_enable = next;
                    ++state->pipeline->state_gen;
                }
            }
            break;
        }
        case OP_STENCIL: {
            p_stencil st;
            if (length < sizeof st) return "Invalid NVN stencil record";
            memcpy(&st, payload, sizeof st);
            VkStencilFaceFlags face = 0;
            if (st.face & NVN_FACE_FRONT) face |= VK_STENCIL_FACE_FRONT_BIT;
            if (st.face & NVN_FACE_BACK) face |= VK_STENCIL_FACE_BACK_BIT;
            if (face) {
                if (st.which == 0) {
                    if (state->pipeline) {
                        const uint32_t v = (uint32_t)st.value_mask;
                        int ch = 0;
                        if ((st.face & NVN_FACE_FRONT) && state->pipeline->stencil_compare_mask[0] != v) { state->pipeline->stencil_compare_mask[0] = v; ch = 1; }
                        if ((st.face & NVN_FACE_BACK) && state->pipeline->stencil_compare_mask[1] != v) { state->pipeline->stencil_compare_mask[1] = v; ch = 1; }
                        if (ch) ++state->pipeline->state_gen;
                    }
                    if (commands && !state->prepare_draw) vkCmdSetStencilCompareMask(commands, face, (uint32_t)st.value_mask);
                } else if (st.which == 1) {
                    if (state->pipeline) {
                        const uint32_t v = (uint32_t)st.mask;
                        int ch = 0;
                        if ((st.face & NVN_FACE_FRONT) && state->pipeline->stencil_write_mask[0] != v) { state->pipeline->stencil_write_mask[0] = v; ch = 1; }
                        if ((st.face & NVN_FACE_BACK) && state->pipeline->stencil_write_mask[1] != v) { state->pipeline->stencil_write_mask[1] = v; ch = 1; }
                        if (ch) ++state->pipeline->state_gen;
                    }
                    if (commands && !state->prepare_draw) vkCmdSetStencilWriteMask(commands, face, (uint32_t)st.mask);
                } else if (st.which == 2) {
                    if (state->pipeline) {
                        const uint32_t v = (uint32_t)st.ref;
                        int ch = 0;
                        if ((st.face & NVN_FACE_FRONT) && state->pipeline->stencil_ref[0] != v) { state->pipeline->stencil_ref[0] = v; ch = 1; }
                        if ((st.face & NVN_FACE_BACK) && state->pipeline->stencil_ref[1] != v) { state->pipeline->stencil_ref[1] = v; ch = 1; }
                        if (ch) ++state->pipeline->state_gen;
                    }
                    if (commands && !state->prepare_draw) vkCmdSetStencilReference(commands, face, (uint32_t)st.ref);
                }
            }
            break;
        }
        case OP_POLY_OFFSET: {
            p_poly_offset po;
            if (length < sizeof po) return "Invalid NVN polygon offset record";
            memcpy(&po, payload, sizeof po);
            /* Maxwell's constant depth bias register uses twice the units passed to NVN. */
            const float units = po.units * 2.0f;
            if (state->pipeline) {
                if (state->pipeline->depth_bias_factor != po.factor ||
                    state->pipeline->depth_bias_units != units ||
                    state->pipeline->depth_bias_clamp != po.clamp) {
                    state->pipeline->depth_bias_factor = po.factor;
                    state->pipeline->depth_bias_units = units;
                    state->pipeline->depth_bias_clamp = po.clamp;
                    ++state->pipeline->state_gen;
                }
            }
            if (commands && !state->set_render_targets) vkCmdSetDepthBias(commands, units, po.clamp, po.factor);
            break;
        }
        case OP_BLEND_COLOR: {
            p_blend_color bc;
            if (length < sizeof bc) return "Invalid NVN blend color record";
            memcpy(&bc, payload, sizeof bc);
            if (state->pipeline && memcmp(state->pipeline->blend_color, bc.rgba, sizeof bc.rgba) != 0) {
                memcpy(state->pipeline->blend_color, bc.rgba, sizeof bc.rgba);
                ++state->pipeline->state_gen;
            }
            if (commands && !state->set_render_targets) vkCmdSetBlendConstants(commands, bc.rgba);
            break;
        }
        case OP_ALPHA_REF: {
            p_alpha_ref ar;
            if (length < sizeof ar) return "Invalid NVN alpha ref record";
            memcpy(&ar, payload, sizeof ar);
            if (state->pipeline && state->pipeline->alpha_ref != ar.ref) {
                state->pipeline->alpha_ref = ar.ref;
                ++state->pipeline->state_gen;
            }
            break;
        }
        case OP_LINE_WIDTH: {
            p_line_width lw;
            if (length < sizeof lw) return "Invalid NVN line width record";
            memcpy(&lw, payload, sizeof lw);
            if (state->pipeline && state->pipeline->line_width != lw.w) {
                state->pipeline->line_width = lw.w;
                ++state->pipeline->state_gen;
            }
            if (commands && !state->prepare_draw) vkCmdSetLineWidth(commands, lw.w);
            break;
        }
        case OP_PATCH_SIZE: {
            p_patch_size ps;
            if (length < sizeof ps) return "Invalid NVN patch size record";
            memcpy(&ps, payload, sizeof ps);
            if (state->pipeline && state->pipeline->patch_size != ps.n) {
                state->pipeline->patch_size = ps.n;
                ++state->pipeline->state_gen;
            }
            break;
        }
        case OP_POINT_SIZE: {
            p_point_size point;
            if (length < sizeof point) return "Invalid NVN point size record";
            memcpy(&point, payload, sizeof point);
            if (state->pipeline && state->pipeline->point_size != point.size) {
                state->pipeline->point_size = point.size;
                ++state->pipeline->state_gen;
            }
            break;
        }
        case OP_PRIM_RESTART: {
            p_prim_restart pr;
            if (length < sizeof pr) return "Invalid NVN primitive restart record";
            memcpy(&pr, payload, sizeof pr);
            if (state->pipeline) {
                const uint32_t on = pr.on ? 1u : 0u;
                if (state->pipeline->prim_restart_enable != on || state->pipeline->prim_restart_index != pr.index) {
                    state->pipeline->prim_restart_enable = on;
                    state->pipeline->prim_restart_index = pr.index;
                    ++state->pipeline->state_gen;
                }
            }
            break;
        }
        case OP_RAST_DISCARD: {
            p_rast_discard rd;
            if (length < sizeof rd) return "Invalid NVN rasterizer discard record";
            memcpy(&rd, payload, sizeof rd);
            if (state->pipeline) {
                const uint32_t on = rd.on ? 1u : 0u;
                if (state->pipeline->rasterizer_discard != on) {
                    state->pipeline->rasterizer_discard = on;
                    ++state->pipeline->state_gen;
                }
            }
            break;
        }
        case OP_RENDER_COND: {
            p_render_cond rc;
            if (length < sizeof rc) return "Invalid NVN render condition record";
            memcpy(&rc, payload, sizeof rc);
            if (state->pipeline) {
                if (rc.mode == 2) state->pipeline->render_enable = 1;
                else if (rc.mode == 3) state->pipeline->render_enable = 0;
                else if (state->eval_render_cond) {
                    state->pipeline->render_enable = state->eval_render_cond(state->context, rc.mode, rc.addr);
                } else if (state->read_u32 && rc.addr) {
                    uint64_t x = (uint64_t)state->read_u32(state->context, rc.addr) |
                                 ((uint64_t)state->read_u32(state->context, rc.addr + 4) << 32);
                    uint64_t y = (uint64_t)state->read_u32(state->context, rc.addr + 16) |
                                 ((uint64_t)state->read_u32(state->context, rc.addr + 20) << 32);
                    state->pipeline->render_enable = (rc.mode == 0) ? (x == y) : (x != y);
                } else {
                    state->pipeline->render_enable = 1;
                }
            }
            break;
        }
        case OP_VP_SWIZZLE:
        case OP_TF_BIND:
        case OP_TF_STATE:
            break;
        case OP_RESET_COUNTER: {
            if (length < 8) return "Invalid NVN ResetCounter record";
            uint64_t type = 0;
            memcpy(&type, payload, 8);
            if (state->reset_counter) {
                const char *err = state->reset_counter(state->context, commands, type);
                if (err) return err;
            }
            break;
        }
        case OP_SET_TEX_POOL:
        case OP_SET_SAMP_POOL: {
            p_set_pool sp;
            if (length < sizeof sp) return "Invalid NVN descriptor pool record";
            memcpy(&sp, payload, sizeof sp);
            if (state->set_pool) {
                const char *err = state->set_pool(state->context, header.op, (uint64_t)(uintptr_t)sp.pool);
                if (err) return err;
            }
            break;
        }
        case OP_BIND_PROGRAM: {
            p_bind_program bind;
            if (length != sizeof bind || !state->bind_program)
                return "Unsupported NVN program binding";
            memcpy(&bind, payload, sizeof bind);
            const char *error = state->bind_program(state->context, commands, bind.prog, bind.stages);
            if (error) return error;
            break;
        }
        case OP_BIND_STATE: {
            const char *error = record_pipeline_state(state->pipeline, payload, length);
            if (error) return error;
            break;
        }
        case OP_BIND_VATTR:
        case OP_BIND_VSTREAM: {
            const char *error = record_vertex_state(state->pipeline, header.op, payload, length);
            if (error) return error;
            break;
        }
        case OP_BIND_VBUF1: {
            p_bind_vbuf1 bind;
            if (length != sizeof bind) return "Invalid NVN vertex buffer record";
            memcpy(&bind, payload, sizeof bind);
            const char *error = bind_vertices(commands, state, &shadow, bind.index, bind.addr, bind.size);
            if (error) return error;
            break;
        }
        case OP_BIND_VBUF: {
            p_bind_vbuf bind;
            if (length < offsetof(p_bind_vbuf, r) || length > sizeof bind)
                return "Invalid NVN vertex buffer record";
            memcpy(&bind, payload, length);
            if (bind.first < 0 || bind.n < 0 || bind.n > 16 ||
                (uint64_t)bind.first + (uint32_t)bind.n > state->vertex_bindings ||
                length != offsetof(p_bind_vbuf, r) + (size_t)bind.n * sizeof(bind.r[0]))
                return "Invalid NVN vertex binding count";
            for (int32_t i = 0; i < bind.n; ++i) {
                const char *error = bind_vertices(commands, state, &shadow, (uint32_t)bind.first + (uint32_t)i,
                                                  bind.r[i].address, bind.r[i].size);
                if (error) return error;
            }
            break;
        }
        case OP_BIND_UBO:
        case OP_BIND_UBO_SMALL: {
            p_bind_buf tmp;
            if (header.op == OP_BIND_UBO_SMALL) {
                if (length != sizeof(p_bind_ubo_small)) return "Invalid NVN small UBO record";
            } else if (length != sizeof(p_bind_buf)) {
                return "Invalid NVN UBO record";
            }
            const p_bind_buf *ub = bind_buf_rec(header.op, payload, &tmp);
            if (state->bind_ubo) {
                const char *err = state->bind_ubo(state->context, commands, ub->stage, ub->index, ub->addr, ub->size);
                if (err) return err;
            }
            break;
        }
        case OP_BIND_SSBO: {
            p_bind_buf sb;
            if (length != sizeof sb) return "Invalid NVN SSBO record";
            memcpy(&sb, payload, sizeof sb);
            if (state->bind_ssbo) {
                const char *err = state->bind_ssbo(state->context, commands, sb.stage, sb.index, sb.addr, sb.size);
                if (err) return err;
            }
            break;
        }
        case OP_BIND_TEX1:
        case OP_BIND_TEX:
        case OP_BIND_SAMP:
        case OP_BIND_IMG: {
            p_bind_handles tmp = {0};
            const p_bind_handles *bh = NULL;
            if (header.op == OP_BIND_TEX1) {
                if (length != sizeof(p_bind_tex1)) return "Invalid NVN single texture record";
                bh = bind_rec(header.op, payload, &tmp);
            } else {
                if (length < offsetof(p_bind_handles, h) || length > sizeof(p_bind_handles))
                    return "Invalid NVN handle bind record";
                memcpy(&tmp, payload, length);
                bh = &tmp;
            }
            if (state->bind_handles) {
                const char *err = state->bind_handles(state->context, commands,
                                                      header.op == OP_BIND_TEX1 ? OP_BIND_TEX : header.op, bh);
                if (err) return err;
            }
            break;
        }
        case OP_UPDATE_UB: {
            if (length < 16) return "Invalid NVN UpdateUniformBuffer record";
            uint64_t dst = 0, n = 0;
            memcpy(&dst, payload, 8);
            memcpy(&n, payload + 8, 8);
            if (n > length - 16) return "Truncated NVN UpdateUniformBuffer payload";
            if (state->update_ub) {
                const char *err = state->update_ub(state->context, commands, dst, payload + 16, n);
                if (err) return err;
            }
            break;
        }
        case OP_COPY_B2B: {
            if (length < 24) return "Invalid NVN CopyBufferToBuffer record";
            uint64_t src = 0, dst = 0, n = 0;
            memcpy(&src, payload, 8);
            memcpy(&dst, payload + 8, 8);
            memcpy(&n, payload + 16, 8);
            if (state->copy_b2b) {
                const char *err = state->copy_b2b(state->context, commands, src, dst, n);
                if (err) return err;
            }
            break;
        }
        case OP_COPY_B2T:
        case OP_COPY_T2B: {
            const size_t base = (sizeof(p_copy_b2t) + 7) & ~(size_t)7;
            if (length < base + 0x80) return "Invalid NVN buffer-texture copy record";
            p_copy_b2t cp;
            memcpy(&cp, payload, sizeof cp);
            const void *tex_snap = payload + base;
            p_copy_strides strides = {0};
            const p_copy_strides *strides_ptr = NULL;
            if (length >= base + 0x80 + sizeof(p_copy_strides)) {
                memcpy(&strides, payload + base + 0x80, sizeof strides);
                strides_ptr = &strides;
            }
            if (header.op == OP_COPY_B2T && state->copy_b2t) {
                const char *err = state->copy_b2t(state->context, commands, &cp, tex_snap, strides_ptr);
                if (err) return err;
            } else if (header.op == OP_COPY_T2B && state->copy_t2b) {
                const char *err = state->copy_t2b(state->context, commands, &cp, tex_snap, strides_ptr);
                if (err) return err;
            }
            break;
        }
        case OP_COPY_T2T: {
            const size_t base = (sizeof(p_copy_t2t) + 7) & ~(size_t)7;
            if (length < base + 0x100) return "Invalid NVN texture copy record";
            p_copy_t2t cp;
            memcpy(&cp, payload, sizeof cp);
            if (state->copy_t2t) {
                const char *err = state->copy_t2t(state->context, commands, &cp,
                                                  payload + base, payload + base + 0x80);
                if (err) return err;
            }
            break;
        }
        case OP_CLEAR_BUF: {
            p_clear_buf cb;
            if (length != sizeof cb) return "Invalid NVN ClearBuffer record";
            memcpy(&cb, payload, sizeof cb);
            if (state->clear_buffer) {
                const char *err = state->clear_buffer(state->context, commands, &cb);
                if (err) return err;
            }
            break;
        }
        case OP_CLEAR_TEX: {
            const size_t base = (sizeof(p_clear_tex) + 7) & ~(size_t)7;
            if (length < base + 0x80) return "Invalid NVN ClearTexture record";
            p_clear_tex ct;
            memcpy(&ct, payload, sizeof ct);
            if (state->clear_texture) {
                const char *err = state->clear_texture(state->context, commands, &ct, payload + base);
                if (err) return err;
            }
            break;
        }
        case OP_DISPATCH: {
            p_dispatch dp;
            if (length < sizeof dp) return "Invalid NVN DispatchCompute record";
            memcpy(&dp, payload, sizeof dp);
            if (state->dispatch_compute) {
                commands = maybe_split_cmd(commands, state, &shadow);
                const char *err = state->dispatch_compute(state->context, commands, &dp);
                if (err) return err;
            }
            break;
        }
        case OP_BARRIER: {
            int32_t bits = 0;
            if (length >= 4) memcpy(&bits, payload, 4);
            if (state->barrier) {
                const char *err = state->barrier(state->context, commands, bits);
                if (err) return err;
            }
            break;
        }
        case OP_SIGNAL_EVENT: {
            if (length < 16) return "Invalid NVN SignalEvent record";
            uint64_t addr = 0; uint32_t mode = 0, val = 0;
            memcpy(&addr, payload, 8);
            memcpy(&mode, payload + 8, 4);
            memcpy(&val, payload + 12, 4);
            if (state->signal_event) {
                const char *err = state->signal_event(state->context, commands, addr, mode, val);
                if (err) return err;
            }
            break;
        }
        case OP_WAIT_EVENT: {
            if (length < 16) return "Invalid NVN WaitEvent record";
            uint64_t addr = 0; uint32_t mode = 0, val = 0;
            memcpy(&addr, payload, 8);
            memcpy(&mode, payload + 8, 4);
            memcpy(&val, payload + 12, 4);
            if (state->wait_event) {
                const char *err = state->wait_event(state->context, commands, addr, mode, val);
                if (err) return err;
            }
            break;
        }
        case OP_REPORT_COUNTER: {
            if (length < 16) return "Invalid NVN ReportCounter record";
            uint64_t type = 0, addr = 0;
            memcpy(&type, payload, 8);
            memcpy(&addr, payload + 8, 8);
            if (state->report_counter) {
                const char *err = state->report_counter(state->context, commands, type, addr);
                if (err) return err;
            }
            break;
        }
        case OP_FENCE_SYNC: {
            if (length < 8) return "Invalid NVN FenceSync record";
            uint64_t addr = 0;
            memcpy(&addr, payload, 8);
            if (state->fence_sync) {
                const char *err = state->fence_sync(state->context, commands, addr);
                if (err) return err;
            }
            break;
        }
        case OP_WAIT_SYNC: {
            if (length < 8) return "Invalid NVN WaitSync record";
            uint64_t addr = 0;
            memcpy(&addr, payload, 8);
            if (state->wait_sync) {
                const char *err = state->wait_sync(state->context, commands, addr);
                if (err) return err;
            }
            break;
        }
        case OP_DRAW_TEX: {
            p_draw_tex dt;
            if (length != sizeof dt) return "Invalid NVN DrawTexture record";
            memcpy(&dt, payload, sizeof dt);
            if (state->draw_texture) {
                const char *err = state->draw_texture(state->context, commands, &dt);
                if (err) return err;
            }
            break;
        }
        case OP_DRAW: {
            if (length != offsetof(p_draw, ind) && length != sizeof(p_draw))
                return "Invalid NVN draw record";
            p_draw draw = {0};
            memcpy(&draw, payload, length);
            if (draw.mdi_cnt) {
                if (!state->read_u32) return "Unsupported NVN indirect-count draw";
                if ((uint32_t)draw.mdi_i >= state->read_u32(state->context, draw.mdi_cnt)) break;
            }
            if (state->pipeline && !state->pipeline->render_enable) break;
            commands = maybe_split_cmd(commands, state, &shadow);
            const char *verr = flush_vertices(commands, state, &shadow);
            if (verr) return verr;
            const char *error = prepare_draw(commands, state, (uint32_t)draw.prim);
            if (error == PC_NVN_SKIP_DRAW) break;
            if (error) return error;
            if (draw.ind) {
                const uint32_t sz = sizeof(VkDrawIndirectCommand);
                const pc_nvn_buffer args = resolve_indirect(state, draw.ind, sz);
                if (!args.buffer) return "Unmapped or misaligned NVN draw arguments";
                vkCmdDrawIndirect(commands, args.buffer, args.offset, 1, sz);
            } else {
                if (draw.first < 0 || draw.count < 0 || draw.instances < 0 || draw.base_instance < 0)
                    return "Invalid NVN direct draw";
                if ((draw.prim == NVN_DRAW_PRIMITIVE_QUADS || draw.prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP) &&
                    state->prepare_indices) {
                    pc_nvn_buffer ib = {0};
                    VkIndexType vk_it = VK_INDEX_TYPE_UINT32;
                    uint32_t out_cnt = 0;
                    const char *ierr = state->prepare_indices(state->context, draw.prim, -1, 0,
                                                              draw.count, draw.first, 0, 0,
                                                              &ib, &vk_it, &out_cnt);
                    if (ierr) return ierr;
                    if (!out_cnt) break;
                    bind_indices_shadowed(commands, &shadow, ib.buffer, ib.offset, vk_it);
                    vkCmdDrawIndexed(commands, out_cnt, draw.instances ? (uint32_t)draw.instances : 1,
                                     0, 0, (uint32_t)draw.base_instance);
                } else {
                    const uint64_t t0 = state->draw_emit_ns ? emit_clock_ns() : 0;
                    vkCmdDraw(commands, (uint32_t)draw.count, draw.instances ? (uint32_t)draw.instances : 1,
                              (uint32_t)draw.first, (uint32_t)draw.base_instance);
                    if (t0) emit_account(state, t0);
                }
            }
            break;
        }
        case OP_DRAW_IDX: {
            if (length != offsetof(p_draw_idx, ind) && length != sizeof(p_draw_idx))
                return "Invalid NVN indexed draw record";
            p_draw_idx draw = {0};
            memcpy(&draw, payload, length);
            if (!state->resolve) return "Unsupported NVN indexed draw";
            if (draw.mdi_cnt) {
                if (!state->read_u32) return "Unsupported NVN indexed draw";
                if ((uint32_t)draw.mdi_i >= state->read_u32(state->context, draw.mdi_cnt)) break;
            }
            if (state->pipeline && !state->pipeline->render_enable) break;
            commands = maybe_split_cmd(commands, state, &shadow);
            const char *verr = flush_vertices(commands, state, &shadow);
            if (verr) return verr;
            const char *error = prepare_draw(commands, state, (uint32_t)draw.prim);
            if (error == PC_NVN_SKIP_DRAW) break;
            if (error) return error;
            if (!draw.ind && (draw.count < 0 || draw.instances < 0 || draw.base_instance < 0))
                return "Invalid NVN indexed direct draw";
            const int needs_expand =
                (draw.itype == NVN_INDEX_TYPE_UNSIGNED_BYTE) ||
                (draw.prim == NVN_DRAW_PRIMITIVE_QUADS || draw.prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP);
            if (needs_expand && state->prepare_indices) {
                uint32_t pr_en = state->pipeline ? state->pipeline->prim_restart_enable : 0;
                uint32_t pr_idx = state->pipeline ? state->pipeline->prim_restart_index : 0;
                int32_t cnt = draw.count;
                uint64_t ibuf_addr = draw.ibuf;
                int32_t base_v = draw.base_vertex;
                uint32_t insts = draw.instances ? (uint32_t)draw.instances : 1;
                uint32_t base_inst = (uint32_t)draw.base_instance;
                if (draw.ind && state->read_u32) {
                    cnt = (int32_t)state->read_u32(state->context, draw.ind + 0);
                    insts = state->read_u32(state->context, draw.ind + 4);
                    uint32_t first_idx = state->read_u32(state->context, draw.ind + 8);
                    base_v = (int32_t)state->read_u32(state->context, draw.ind + 12);
                    base_inst = state->read_u32(state->context, draw.ind + 16);
                    uint32_t s = draw.itype == NVN_INDEX_TYPE_UNSIGNED_BYTE ? 1u
                               : draw.itype == NVN_INDEX_TYPE_UNSIGNED_SHORT ? 2u : 4u;
                    ibuf_addr += (uint64_t)first_idx * s;
                    if (!cnt || !insts) break;
                } else if (draw.ind) {
                    return "Unsupported NVN indexed indirect expansion";
                }
                pc_nvn_buffer resolved = {0};
                VkIndexType type = VK_INDEX_TYPE_UINT16;
                uint32_t out_cnt = 0;
                const char *ierr = state->prepare_indices(state->context, draw.prim, draw.itype,
                                                          ibuf_addr, cnt, 0, pr_en, pr_idx,
                                                          &resolved, &type, &out_cnt);
                if (ierr) return ierr;
                if (!out_cnt) break;
                bind_indices_shadowed(commands, &shadow, resolved.buffer, resolved.offset, type);
                vkCmdDrawIndexed(commands, out_cnt, insts, 0, base_v, base_inst);
                break;
            }
            VkIndexType type;
            uint32_t stride;
            switch (draw.itype) {
            case NVN_INDEX_TYPE_UNSIGNED_SHORT: type = VK_INDEX_TYPE_UINT16; stride = 2; break;
            case NVN_INDEX_TYPE_UNSIGNED_INT: type = VK_INDEX_TYPE_UINT32; stride = 4; break;
            default: return "Unsupported NVN index type";
            }
            pc_nvn_buffer resolved = {0};
            state->resolve(state->context, draw.ibuf, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &resolved);
            const uint64_t index_bytes = draw.ind ? stride : (uint64_t)draw.count * stride;
            if (!resolved.buffer || resolved.offset % stride || index_bytes > resolved.available)
                return "Unmapped or misaligned NVN index buffer range";
            bind_indices_shadowed(commands, &shadow, resolved.buffer, resolved.offset, type);
            if (draw.ind) {
                const uint32_t sz = sizeof(VkDrawIndexedIndirectCommand);
                const pc_nvn_buffer args = resolve_indirect(state, draw.ind, sz);
                if (!args.buffer) return "Unmapped or misaligned NVN indexed draw arguments";
                vkCmdDrawIndexedIndirect(commands, args.buffer, args.offset, 1, sz);
            } else {
                const uint64_t t0 = state->draw_emit_ns ? emit_clock_ns() : 0;
                vkCmdDrawIndexed(commands, (uint32_t)draw.count, draw.instances ? (uint32_t)draw.instances : 1,
                                 0, draw.base_vertex, (uint32_t)draw.base_instance);
                if (t0) emit_account(state, t0);
            }
            break;
        }
        case OP_MULTI_DRAW: {
            p_multi_draw md;
            if (length != sizeof md) return "Invalid NVN multi-draw record";
            memcpy(&md, payload, sizeof md);
            if (state->pipeline && !state->pipeline->render_enable) break;
            if (md.max <= 0 || md.stride < 0 || !state->resolve) break;
            uint32_t draw_cnt = (uint32_t)md.max;
            if (md.cnt && state->read_u32) {
                uint32_t actual = state->read_u32(state->context, md.cnt);
                if (actual < draw_cnt) draw_cnt = actual;
                if (!draw_cnt) break;
            }
            commands = maybe_split_cmd(commands, state, &shadow);
            const char *verr = flush_vertices(commands, state, &shadow);
            if (verr) return verr;
            const char *error = prepare_draw(commands, state, (uint32_t)md.prim);
            if (error == PC_NVN_SKIP_DRAW) break;
            if (error) return error;
            if (md.itype >= 0) {
                VkIndexType type = md.itype == NVN_INDEX_TYPE_UNSIGNED_SHORT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
                pc_nvn_buffer resolved = {0};
                state->resolve(state->context, md.ibuf, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &resolved);
                if (!resolved.buffer) return "Unmapped NVN multi-draw index buffer";
                bind_indices_shadowed(commands, &shadow, resolved.buffer, resolved.offset, type);
                const uint32_t stride = md.stride ? (uint32_t)md.stride : (uint32_t)sizeof(VkDrawIndexedIndirectCommand);
                const pc_nvn_buffer args = resolve_indirect(state, md.ind, stride);
                if (!args.buffer) return "Unmapped NVN multi-draw indirect buffer";
                vkCmdDrawIndexedIndirect(commands, args.buffer, args.offset, draw_cnt, stride);
            } else {
                const uint32_t stride = md.stride ? (uint32_t)md.stride : (uint32_t)sizeof(VkDrawIndirectCommand);
                const pc_nvn_buffer args = resolve_indirect(state, md.ind, stride);
                if (!args.buffer) return "Unmapped NVN multi-draw indirect buffer";
                vkCmdDrawIndirect(commands, args.buffer, args.offset, draw_cnt, stride);
            }
            break;
        }
        default:
            return "Unsupported NVN opcode";
        }
        bytes += header.size;
        size -= header.size;
    }
    return "NVN stream has no end record";
}

static size_t put_record(uint8_t *output, uint32_t opcode, const void *payload, size_t length) {
    op_hdr header = {opcode, (uint32_t)(sizeof header + length)};
    memcpy(output, &header, sizeof header);
    if (length) memcpy(output + sizeof header, payload, length);
    return header.size;
}

size_t pc_nvn_probe_stream(void *output, size_t capacity, uint32_t primitive,
                           const void *program, uint64_t vertices, uint32_t vertex_bytes,
                           uint64_t indices, uint64_t indirect) {
    const size_t indexed_size = indirect ? sizeof(p_draw_idx) : offsetof(p_draw_idx, ind);
    const size_t direct_size = indirect ? sizeof(p_draw) : offsetof(p_draw, ind);
    const size_t draw_size = indices ? indexed_size : direct_size;
    const size_t needed = 5 * sizeof(op_hdr) + sizeof(p_clear_color) + sizeof(p_bind_program) +
                          sizeof(p_bind_vbuf1) + draw_size;
    if (!output || capacity < needed) return 0;
    uint8_t *bytes = output;
    const p_clear_color clear = {.mask = 0xf, .rgba = {0.035f, 0.055f, 0.09f, 1.0f}};
    const p_bind_program bind = {.prog = program, .stages = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT};
    const p_bind_vbuf1 vertex = {.size = vertex_bytes, .addr = vertices};
    bytes += put_record(bytes, OP_CLEAR_COLOR, &clear, sizeof clear);
    bytes += put_record(bytes, OP_BIND_PROGRAM, &bind, sizeof bind);
    bytes += put_record(bytes, OP_BIND_VBUF1, &vertex, sizeof vertex);
    if (indices) {
        const p_draw_idx draw = {.prim = (int32_t)primitive, .itype = NVN_INDEX_TYPE_UNSIGNED_SHORT,
                                 .count = 3, .ibuf = indices, .ind = indirect};
        bytes += put_record(bytes, OP_DRAW_IDX, &draw, draw_size);
    } else {
        const p_draw draw = {.prim = (int32_t)primitive, .count = 3, .ind = indirect};
        bytes += put_record(bytes, OP_DRAW, &draw, draw_size);
    }
    put_record(bytes, OP_END, NULL, 0);
    return needed;
}
