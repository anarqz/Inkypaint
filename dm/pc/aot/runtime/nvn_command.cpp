// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"
#include "nvn_obj.h"

#include <array>
#include <limits>
#include <unordered_set>
#include <vector>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr uint32_t CommandMagic = 0x42444d43;
struct CommandBuffer {
    uint32_t magic, recording;
    uint64_t command_cursor, guest_flags, command_end, chunk;
    uint64_t callback, callback_data, device, command_begin;
    uint64_t control_cursor, control_end, control_begin, handle, last_entry, pending;
    uint32_t command_callback_enabled;
};
static_assert(offsetof(CommandBuffer, guest_flags) == 0x10);
static_assert(sizeof(CommandBuffer) <= sizeof(NVNcommandBuffer));

CommandBuffer load(const Ctx *context, uint64_t address) {
    auto buffer = read_guest<CommandBuffer>(context, address);
    if (buffer.magic != CommandMagic) throw std::runtime_error("Invalid NVN command buffer");
    return buffer;
}

void initialize(Ctx *context) {
    CommandBuffer buffer{};
    buffer.magic = CommandMagic;
    buffer.device = context->x[1];
    buffer.command_callback_enabled = 1;
    write_guest(context, context->x[0], buffer);
    context->x[0] = 1;
}

void finalize(Ctx *context) { write_guest(context, context->x[0], uint32_t{0}); }

template<auto Member> void set_member(Ctx *context) {
    auto buffer = load(context, context->x[0]);
    buffer.*Member = context->x[1];
    write_guest(context, context->x[0], buffer);
}

template<auto Member> void get_member(Ctx *context) {
    context->x[0] = load(context, context->x[0]).*Member;
}

template<auto End, auto Start> void get_memory(Ctx *context) {
    const auto buffer = load(context, context->x[0]);
    context->x[0] = buffer.*End - buffer.*Start;
}

void request_memory(Ctx *context, uint64_t address, CommandBuffer &buffer,
                    NVNcommandBufferMemoryEvent event, uint64_t size) {
    if (!buffer.callback || (event == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY &&
                             !buffer.command_callback_enabled))
        throw std::runtime_error("[RED] NVN command buffer ran out of guest memory");
    write_guest(context, address, buffer);
    context->x[0] = address;
    context->x[1] = event;
    context->x[2] = size;
    context->x[3] = buffer.callback_data;
    call_indirect(context, buffer.callback);
    buffer = load(context, address);
}

void push_control(Ctx *context, uint64_t address, CommandBuffer &buffer, uint64_t entry) {
    // Keep a link slot after every non-final entry so AddControlMemory can
    // extend the current list, including when the game calls it directly.
    const auto needed = (entry & CTL_LAST ? 1 : 2) * sizeof(uint64_t);
    if (buffer.control_end - buffer.control_cursor < needed) {
        request_memory(context, address, buffer, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_CONTROL_MEMORY, needed);
        if (buffer.control_end - buffer.control_cursor < needed)
            throw std::runtime_error("[RED] NVN control memory callback gave insufficient space");
    }
    write_guest(context, buffer.control_cursor, entry);
    if (!buffer.handle) buffer.handle = buffer.control_cursor;
    buffer.last_entry = buffer.control_cursor;
    buffer.control_cursor += sizeof(uint64_t);
}

void close_chunk(CommandBuffer &buffer) {
    if (!buffer.chunk) return;
    if (buffer.pending) throw std::logic_error("NVN command chunk closed with a pending entry");
    const auto start = reinterpret_cast<const void *>(buffer.chunk);
    buffer.pending = ctl_e(CTL_CHUNK, start, buffer.command_cursor - buffer.chunk);
    buffer.chunk = 0;
}

void flush_chunk(Ctx *context, uint64_t address, CommandBuffer &buffer) {
    if (!buffer.pending) return;
    const auto entry = buffer.pending;
    buffer.pending = 0;
    push_control(context, address, buffer, entry);
}

void add_command_memory(Ctx *context) {
    auto buffer = load(context, context->x[0]);
    const auto pool = read_guest<Pool>(context, context->x[1]);
    const auto offset = context->x[2], size = context->x[3];
    if (pool.magic != PoolMagic || offset > pool.size || size > pool.size - offset)
        throw std::runtime_error("NVN command allocation is outside its pool");
    const auto start = pool.storage + offset;
    if (start % 8 || !size || horizon(context).arena.writable(start, size).empty())
        throw std::runtime_error("Invalid NVN command allocation");
    close_chunk(buffer);
    buffer.command_cursor = buffer.command_begin = start;
    buffer.command_end = start + size;
    write_guest(context, context->x[0], buffer);
}

void add_control_memory(Ctx *context) {
    auto buffer = load(context, context->x[0]);
    const auto start = context->x[1], size = context->x[2];
    const auto padding = (uint64_t(0) - start) & 7;
    if (!start || size <= padding || horizon(context).arena.writable(start, size).empty())
        throw std::runtime_error("Invalid NVN command control allocation");
    const auto aligned = start + padding;
    const auto length = (size - padding) & ~uint64_t(7);
    if (buffer.recording && buffer.handle) {
        if (!length) return;
        if (aligned >= buffer.control_begin && aligned <= buffer.control_cursor)
            throw std::runtime_error("NVN control grant overlaps its command list");
        const auto next = reinterpret_cast<const void *>(aligned);
        write_guest(context, buffer.control_cursor, ctl_e(CTL_LINK, next, 0));
    }
    buffer.control_cursor = buffer.control_begin = aligned;
    buffer.control_end = aligned + length;
    write_guest(context, context->x[0], buffer);
}

void begin(Ctx *context) {
    auto buffer = load(context, context->x[0]);
    if (buffer.recording) throw std::runtime_error("NVN command buffer is already recording");
    buffer.recording = 1;
    buffer.chunk = buffer.handle = buffer.last_entry = buffer.pending = 0;
    write_guest(context, context->x[0], buffer);
}

void end(Ctx *context) {
    const auto address = context->x[0];
    auto buffer = load(context, address);
    if (!buffer.recording) throw std::runtime_error("NVN command buffer is not recording");
    close_chunk(buffer);
    if (buffer.pending || !buffer.handle) {
        const auto final = buffer.pending ? buffer.pending : ctl_e(CTL_CHUNK, nullptr, 0);
        buffer.pending = 0;
        push_control(context, address, buffer, final | CTL_LAST);
    } else {
        const auto last = read_guest<uint64_t>(context, buffer.last_entry);
        write_guest(context, buffer.last_entry, last | CTL_LAST);
    }
    buffer.recording = 0;
    write_guest(context, address, buffer);
    context->x[0] = buffer.handle;
}

void record_bytes(Ctx *context, uint32_t opcode, const void *payload, size_t payload_size) {
    const auto address = context->x[0];
    auto buffer = load(context, address);
    if (!buffer.recording) throw std::runtime_error("NVN command buffer is not recording");
    const auto length = (sizeof(op_hdr) + payload_size + 7) & ~size_t(7);
    if (length > CTL_CHUNK_MAX) throw std::runtime_error("NVN command record exceeds chunk capacity");
    if (buffer.command_end - buffer.command_cursor < length) {
        request_memory(context, address, buffer, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, length);
        if (buffer.command_end - buffer.command_cursor < length)
            throw std::runtime_error("[RED] NVN command memory callback gave insufficient space");
    }
    if (buffer.chunk && buffer.command_cursor - buffer.chunk + length > CTL_CHUNK_MAX)
        close_chunk(buffer);
    flush_chunk(context, address, buffer);
    if (!buffer.chunk) buffer.chunk = buffer.command_cursor;
    const op_hdr header{opcode, static_cast<uint32_t>(length)};
    const auto output = horizon(context).arena.writable(buffer.command_cursor, length);
    if (output.size() != length) throw std::runtime_error("Invalid NVN command memory for record");
    std::memcpy(output.data(), &header, sizeof header);
    std::memcpy(output.data() + sizeof header, payload, payload_size);
    std::ranges::fill(output.subspan(sizeof header + payload_size), uint8_t{0});
    buffer.command_cursor += length;
    write_guest(context, address, buffer);
}

template<typename Visit> void visit_pieces(Ctx *context, uint64_t cursor, Visit visit) {
    std::unordered_set<uint64_t> links;
    for (;;) {
        if (!cursor || (cursor & 7)) throw std::runtime_error("Invalid NVN command handle");
        const auto entry = read_guest<uint64_t>(context, cursor);
        const auto address = reinterpret_cast<uintptr_t>(ctl_addr(entry));
        if (ctl_kind(entry) == CTL_LINK) {
            if (entry & CTL_LAST || ctl_len(entry) || !links.insert(address).second)
                throw std::runtime_error("Invalid link in NVN command list");
            cursor = address;
            continue;
        }
        if (ctl_kind(entry) != CTL_CHUNK) throw std::runtime_error("Invalid NVN command list entry");
        size_t length = ctl_len(entry);
        if (length == CTL_ONE) {
            length = read_guest<op_hdr>(context, address).size;
            if (length < sizeof(op_hdr) || (length & 7))
                throw std::runtime_error("Invalid NVN record size");
        }
        if (length) {
            const auto bytes = horizon(context).arena.readable_prefix(address, length);
            if (bytes.size() != length) throw std::runtime_error("Unmapped NVN command chunk");
            visit(entry & ~CTL_LAST, bytes);
        }
        if (entry & CTL_LAST) return;
        cursor += sizeof(uint64_t);
    }
}

template<typename Visit> void visit_handles(Ctx *context, Visit visit) {
    const auto count = static_cast<int32_t>(context->x[1]);
    if (count < 0) throw std::runtime_error("Invalid NVN command handle count");
    if (!count) return;
    const auto length = sizeof(uint64_t) * size_t(count);
    const auto handles = horizon(context).arena.readable_prefix(context->x[2], length);
    if (handles.size() != length) throw std::runtime_error("Invalid NVN command handle array");
    for (int32_t i = 0; i < count; ++i) {
        uint64_t handle;
        std::memcpy(&handle, handles.data() + sizeof(handle) * size_t(i), sizeof(handle));
        visit_pieces(context, handle, visit);
    }
}

void call_commands(Ctx *context) {
    const auto address = context->x[0];
    auto buffer = load(context, address);
    if (!buffer.recording) throw std::runtime_error("NVN command buffer is not recording");

    // The called control list can be reused immediately. Its command
    // memory stays referenced until the caller's recording is submitted.
    std::vector<uint64_t> pieces;
    visit_handles(context, [&](uint64_t entry, auto) { pieces.push_back(entry); });
    if (pieces.empty()) return;
    close_chunk(buffer);
    for (const auto entry : pieces) {
        flush_chunk(context, address, buffer);
        buffer.pending = entry;
    }
    write_guest(context, address, buffer);
}

void copy_commands(Ctx *context) {
    const auto address = context->x[0];
    if (!load(context, address).recording) throw std::runtime_error("NVN command buffer is not recording");

    // Snapshot before calling the game for more memory. It can recycle the
    // source blocks when it allocates new recording space.
    std::vector<uint8_t> commands;
    visit_handles(context, [&](uint64_t, auto bytes) {
        while (!bytes.empty()) {
            op_hdr header;
            if (bytes.size() < sizeof header) throw std::runtime_error("Incomplete NVN command header");
            std::memcpy(&header, bytes.data(), sizeof header);
            if (header.size < sizeof header || (header.size & 7) || header.size > bytes.size())
                throw std::runtime_error("Invalid NVN command chunk record");
            commands.insert(commands.end(), bytes.begin(), bytes.begin() + header.size);
            bytes = bytes.subspan(header.size);
        }
    });
    for (size_t offset = 0; offset < commands.size();) {
        op_hdr header;
        std::memcpy(&header, commands.data() + offset, sizeof header);
        context->x[0] = address;
        record_bytes(context, header.op, commands.data() + offset + sizeof header, header.size - sizeof header);
        offset += header.size;
    }
}

template<typename Payload> void record(Ctx *context, uint32_t opcode, const Payload &payload) {
    record_bytes(context, opcode, &payload, sizeof payload);
}

template<typename State, int32_t Kind> void bind_pipeline_state(Ctx *context) {
    p_bind_state payload{};
    payload.kind = Kind;
    const auto state = read_guest<State>(context, context->x[1]);
    std::memcpy(payload.bytes, &state, sizeof state);
    record_bytes(context, OP_BIND_STATE, &payload, offsetof(p_bind_state, bytes) + sizeof state);
}

template<typename Payload, uint32_t Opcode> void bind_vertex_state(Ctx *context) {
    Payload payload{};
    const auto count = static_cast<uint32_t>(context->x[1]);
    if (count > std::size(payload.st)) throw std::runtime_error("Invalid NVN vertex state count");
    payload.n = static_cast<int32_t>(count);
    const auto length = count * sizeof(payload.st[0]);
    if (length) {
        const auto input = horizon(context).arena.readable_prefix(context->x[2], length);
        if (input.size() != length) throw std::runtime_error("Invalid NVN vertex state list");
        std::memcpy(payload.st, input.data(), length);
    }
    record_bytes(context, Opcode, &payload, offsetof(Payload, st) + length);
}

void clear_color(Ctx *context) {
    p_clear_color payload{};
    payload.index = static_cast<int32_t>(context->x[1]);
    payload.mask = static_cast<int32_t>(context->x[3]);
    const auto color = read_guest<std::array<float, 4>>(context, context->x[2]);
    std::copy(color.begin(), color.end(), payload.rgba);
    record(context, OP_CLEAR_COLOR, payload);
}

void bind_program(Ctx *context) {
    p_bind_program payload{};
    // The replay receives a guest program identity in the opaque field.
    payload.prog = reinterpret_cast<const prog_t *>(context->x[1]);
    payload.stages = static_cast<int32_t>(context->x[2]);
    record(context, OP_BIND_PROGRAM, payload);
}

void record_vertex_buffers(Ctx *context, uint32_t first, std::span<const NVNbufferRange> ranges) {
    if (first >= 16 && ranges.size() == 1 && !ranges[0].address && !ranges[0].size) return;
    if (first >= 16 || ranges.size() > 16 - first)
        throw std::runtime_error("Invalid NVN vertex buffer binding range");
    if (ranges.size() == 1 && ranges[0].size <= UINT32_MAX) {
        record(context, OP_BIND_VBUF1, p_bind_vbuf1{first, uint32_t(ranges[0].size), ranges[0].address});
        return;
    }
    p_bind_vbuf payload{};
    payload.first = static_cast<int32_t>(first);
    payload.n = static_cast<int32_t>(ranges.size());
    std::ranges::copy(ranges, payload.r);
    record_bytes(context, OP_BIND_VBUF, &payload, offsetof(p_bind_vbuf, r) + ranges.size_bytes());
}

void bind_vertex_buffer(Ctx *context) {
    const NVNbufferRange range{context->x[2], context->x[3]};
    record_vertex_buffers(context, static_cast<uint32_t>(context->x[1]), {&range, 1});
}

void bind_vertex_buffers(Ctx *context) {
    const auto count = static_cast<uint32_t>(context->x[2]);
    std::array<NVNbufferRange, 16> ranges{};
    if (count > ranges.size()) throw std::runtime_error("Invalid NVN vertex buffer count");
    if (count) {
        const auto length = sizeof(NVNbufferRange) * count;
        const auto input = horizon(context).arena.readable_prefix(context->x[3], length);
        if (input.size() != length) throw std::runtime_error("Invalid NVN vertex buffer list");
        std::memcpy(ranges.data(), input.data(), length);
    }
    record_vertex_buffers(context, static_cast<uint32_t>(context->x[1]), {ranges.data(), count});
}

void draw_arrays(Ctx *context) {
    p_draw payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.first = static_cast<int32_t>(context->x[2]);
    payload.count = static_cast<int32_t>(context->x[3]);
    record(context, OP_DRAW, payload);
}

void draw_elements(Ctx *context) {
    p_draw_idx payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.itype = static_cast<int32_t>(context->x[2]);
    payload.count = static_cast<int32_t>(context->x[3]);
    payload.ibuf = context->x[4];
    record(context, OP_DRAW_IDX, payload);
}

void set_scissor(Ctx *context) {
    const p_scissor payload{static_cast<int32_t>(context->x[1]), static_cast<int32_t>(context->x[2]),
                            static_cast<int32_t>(context->x[3]), static_cast<int32_t>(context->x[4])};
    record(context, OP_SCISSOR, payload);
}

void debug_label(Ctx *) {
    // Labels do not change the command list.
}

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnCommandBufferInitialize", initialize},
    {"nvnCommandBufferFinalize", finalize},
    {"nvnCommandBufferSetDebugLabel", debug_label},
    {"nvnCommandBufferSetMemoryCallback", set_member<&CommandBuffer::callback>},
    {"nvnCommandBufferSetMemoryCallbackData", set_member<&CommandBuffer::callback_data>},
    {"nvnCommandBufferSetCommandMemoryCallbackEnabled", set_member<&CommandBuffer::command_callback_enabled>},
    {"nvnCommandBufferGetMemoryCallback", get_member<&CommandBuffer::callback>},
    {"nvnCommandBufferGetMemoryCallbackData", get_member<&CommandBuffer::callback_data>},
    {"nvnCommandBufferAddCommandMemory", add_command_memory},
    {"nvnCommandBufferAddControlMemory", add_control_memory},
    {"nvnCommandBufferGetCommandMemorySize", get_memory<&CommandBuffer::command_end, &CommandBuffer::command_begin>},
    {"nvnCommandBufferGetCommandMemoryUsed", get_memory<&CommandBuffer::command_cursor, &CommandBuffer::command_begin>},
    {"nvnCommandBufferGetCommandMemoryFree", get_memory<&CommandBuffer::command_end, &CommandBuffer::command_cursor>},
    {"nvnCommandBufferGetControlMemorySize", get_memory<&CommandBuffer::control_end, &CommandBuffer::control_begin>},
    {"nvnCommandBufferGetControlMemoryUsed", get_memory<&CommandBuffer::control_cursor, &CommandBuffer::control_begin>},
    {"nvnCommandBufferGetControlMemoryFree", get_memory<&CommandBuffer::control_end, &CommandBuffer::control_cursor>},
    {"nvnCommandBufferBeginRecording", begin},
    {"nvnCommandBufferEndRecording", end},
    {"nvnCommandBufferIsRecording", get_member<&CommandBuffer::recording>},
    {"nvnCommandBufferCallCommands", call_commands},
    {"nvnCommandBufferCopyCommands", copy_commands},
    {"nvnCommandBufferClearColor", clear_color},
    {"nvnCommandBufferBindProgram", bind_program},
    {"nvnCommandBufferBindBlendState", bind_pipeline_state<blend_st, 0>},
    {"nvnCommandBufferBindColorState", bind_pipeline_state<color_st, 1>},
    {"nvnCommandBufferBindChannelMaskState", bind_pipeline_state<chmask_st, 2>},
    {"nvnCommandBufferBindMultisampleState", bind_pipeline_state<ms_st, 3>},
    {"nvnCommandBufferBindPolygonState", bind_pipeline_state<poly_st, 4>},
    {"nvnCommandBufferBindDepthStencilState", bind_pipeline_state<ds_st, 5>},
    {"nvnCommandBufferBindVertexAttribState", bind_vertex_state<p_bind_vattr, OP_BIND_VATTR>},
    {"nvnCommandBufferBindVertexStreamState", bind_vertex_state<p_bind_vstream, OP_BIND_VSTREAM>},
    {"nvnCommandBufferBindVertexBuffer", bind_vertex_buffer},
    {"nvnCommandBufferBindVertexBuffers", bind_vertex_buffers},
    {"nvnCommandBufferDrawArrays", draw_arrays},
    {"nvnCommandBufferDrawElements", draw_elements},
    {"nvnCommandBufferSetScissor", set_scissor},
};
} // namespace

GuestFn nvn_command_override(std::string_view name) {
    if (!name.starts_with("nvnCommandBuffer")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
