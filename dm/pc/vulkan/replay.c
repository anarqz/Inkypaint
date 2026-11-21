// SPDX-License-Identifier: MIT
#include "replay.h"
#include "../nvn_state.h"

static const char *bind_vertices(VkCommandBuffer commands, const pc_nvn_replay_state *state,
                                 uint32_t slot, uint64_t address, uint64_t size) {
    if (slot >= state->vertex_bindings || !state->resolve || !size)
        return "Unsupported NVN vertex buffer binding";
    pc_nvn_buffer resolved = {0};
    state->resolve(state->context, address, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &resolved);
    if (!resolved.buffer || size > resolved.available) return "Unmapped NVN vertex buffer range";
    vkCmdBindVertexBuffers(commands, slot, 1, &resolved.buffer, &resolved.offset);
    return NULL;
}

static pc_nvn_buffer resolve_indirect(const pc_nvn_replay_state *state, uint64_t address, uint32_t length) {
    pc_nvn_buffer buffer = {0};
    if (state->resolve)
        state->resolve(state->context, address, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &buffer);
    if (!buffer.buffer || buffer.offset % 4 || buffer.available < length) return (pc_nvn_buffer){0};
    return buffer;
}

static const char *record_vertex_state(pc_nvn_vertex_state *vertex, uint32_t op,
                                        const uint8_t *payload, size_t length) {
    int32_t first, count;
    if (!vertex || length < 8) return "Missing NVN vertex layout";
    memcpy(&first, payload, sizeof first);
    memcpy(&count, payload + 4, sizeof count);
    const int attributes = op == OP_BIND_VATTR;
    const int capacity = attributes ? PC_NVN_ATTRIBUTES : PC_NVN_STREAMS;
    const size_t stride = attributes ? sizeof(va_st) : sizeof(vs_st);
    if (first < 0 || first > capacity || count < 0 || count > capacity - first ||
        length != ((8 + stride * count + 7) & ~(size_t)7))
        return "Invalid NVN vertex layout bounds";
    payload += 8;
    for (int32_t i = 0; i < count; ++i, payload += stride) {
        if (attributes) {
            va_st entry;
            memcpy(&entry, payload, sizeof entry);
            vertex->attributes[first + i] = (pc_nvn_vertex_attribute){entry.fmt, entry.stream, entry.offset};
        } else {
            vs_st entry;
            memcpy(&entry, payload, sizeof entry);
            vertex->streams[first + i] = (pc_nvn_vertex_stream){entry.stride, entry.divisor};
        }
    }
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
    // The capture stream also accepts the original full-size state record.
    if (length != ((prefix + bytes + 7) & ~(size_t)7) && length != ((sizeof bind + 7) & ~(size_t)7))
        return "Invalid NVN pipeline state length";
    memcpy(destination, bind.bytes, bytes);
    return NULL;
}

static const char *prepare_draw(VkCommandBuffer commands, const pc_nvn_replay_state *state,
                                 uint32_t primitive) {
    if (state->prepare_draw) return state->prepare_draw(state->context, commands, primitive, state->pipeline);
    return primitive == state->primitive ? NULL : "Unsupported NVN draw for the bound pipeline";
}

const char *pc_nvn_replay(VkCommandBuffer commands, const void *records, size_t size,
                         VkExtent2D extent, const pc_nvn_replay_state *state) {
    if (!records || !state) return "Missing NVN stream or replay state";
    const uint8_t *bytes = records;
    while (size >= sizeof(op_hdr)) {
        op_hdr header;
        memcpy(&header, bytes, sizeof header);
        if (header.size < sizeof header || header.size > size || header.size % 8)
            return "Invalid NVN record size";

        const void *payload = bytes + sizeof header;
        size_t length = header.size - sizeof header;
        switch (header.op) {
        case OP_END:
            return header.size == sizeof header && size == sizeof header ? NULL : "Invalid NVN end record";
        case OP_CLEAR_COLOR: {
            p_clear_color clear;
            if (length != sizeof clear) return "Invalid NVN color clear";
            memcpy(&clear, payload, sizeof clear);
            if (clear.index != 0 || clear.mask != 0xf)
                return "NVN replay supports a full clear of color attachment zero";
            VkClearAttachment attachment = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT};
            memcpy(attachment.clearValue.color.float32, clear.rgba, sizeof clear.rgba);
            VkClearRect rect = {.rect = {.extent = extent}, .layerCount = 1};
            vkCmdClearAttachments(commands, 1, &attachment, 1, &rect);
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
            const char *error = record_vertex_state(state->pipeline ? &state->pipeline->vertex : NULL, header.op, payload, length);
            if (error) return error;
            break;
        }
        case OP_BIND_VBUF1: {
            p_bind_vbuf1 bind;
            if (length != sizeof bind) return "Invalid NVN vertex buffer record";
            memcpy(&bind, payload, sizeof bind);
            const char *error = bind_vertices(commands, state, bind.index, bind.addr, bind.size);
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
                const char *error = bind_vertices(commands, state, (uint32_t)bind.first + (uint32_t)i,
                                                  bind.r[i].address, bind.r[i].size);
                if (error) return error;
            }
            break;
        }
        case OP_DRAW: {
            if (length != offsetof(p_draw, ind) && length != sizeof(p_draw))
                return "Invalid NVN draw record";
            p_draw draw = {0};
            memcpy(&draw, payload, length);
            if (draw.mdi_cnt) return "Unsupported NVN indirect-count draw";
            const char *error = prepare_draw(commands, state, (uint32_t)draw.prim);
            if (error) return error;
            if (draw.ind) {
                const uint32_t size = sizeof(VkDrawIndirectCommand);
                const pc_nvn_buffer args = resolve_indirect(state, draw.ind, size);
                if (!args.buffer) return "Unmapped or misaligned NVN draw arguments";
                vkCmdDrawIndirect(commands, args.buffer, args.offset, 1, size);
            } else {
                if (draw.first < 0 || draw.count < 0 || draw.instances < 0 || draw.base_instance < 0)
                    return "Invalid NVN direct draw";
                vkCmdDraw(commands, (uint32_t)draw.count, draw.instances ? (uint32_t)draw.instances : 1,
                          (uint32_t)draw.first, (uint32_t)draw.base_instance);
            }
            break;
        }
        case OP_DRAW_IDX: {
            if (length != offsetof(p_draw_idx, ind) && length != sizeof(p_draw_idx))
                return "Invalid NVN indexed draw record";
            p_draw_idx draw = {0};
            memcpy(&draw, payload, length);
            if (draw.mdi_cnt || !state->resolve) return "Unsupported NVN indexed draw";
            const char *error = prepare_draw(commands, state, (uint32_t)draw.prim);
            if (error) return error;
            if (!draw.ind && (draw.count < 0 || draw.instances < 0 || draw.base_instance < 0))
                return "Invalid NVN indexed direct draw";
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
            vkCmdBindIndexBuffer(commands, resolved.buffer, resolved.offset, type);
            if (draw.ind) {
                const uint32_t size = sizeof(VkDrawIndexedIndirectCommand);
                const pc_nvn_buffer args = resolve_indirect(state, draw.ind, size);
                if (!args.buffer) return "Unmapped or misaligned NVN indexed draw arguments";
                vkCmdDrawIndexedIndirect(commands, args.buffer, args.offset, 1, size);
            } else {
                vkCmdDrawIndexed(commands, (uint32_t)draw.count, draw.instances ? (uint32_t)draw.instances : 1,
                                 0, draw.base_vertex, (uint32_t)draw.base_instance);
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
