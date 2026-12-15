// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"
#include "nvn_obj.h"
#include "ui_icons.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <unordered_set>
#include <vector>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr uint32_t CommandMagic = 0x42444d43;
constexpr uint32_t ProgramMagic = 0x474f5250; // 'PROG'
constexpr uint32_t EventMagic = 0x544e5645;   // 'EVNT'
constexpr size_t TexSnapSlot = 0x80;          // >= sizeof(NvnTexture) and sizeof(tex_t)
static_assert(sizeof(NvnTexture) <= TexSnapSlot);

struct CommandBuffer {
    uint32_t magic, recording;
    uint64_t command_cursor, guest_flags, command_end, chunk;
    uint64_t callback, callback_data, device, command_begin;
    uint64_t control_cursor, control_end, control_begin, handle, last_entry, pending;
    int64_t copy_row_stride, copy_image_stride;
    uint32_t command_callback_enabled;
    uint32_t reserved;
};
static_assert(offsetof(CommandBuffer, guest_flags) == 0x10);
static_assert(sizeof(CommandBuffer) <= sizeof(NVNcommandBuffer));

struct GuestProgramHeader {
    uint32_t magic, nstage;
    uint64_t sd[12];
    uint64_t serial;
};

struct GuestEventHeader {
    uint32_t magic, reserved;
    uint64_t value_addr, pool;
    int64_t offset;
};

CommandBuffer load(const Ctx *context, uint64_t address) {
    auto buffer = read_guest<CommandBuffer>(context, address);
    if (buffer.magic != CommandMagic) throw std::runtime_error("Invalid NVN command buffer");
    return buffer;
}

CommandBuffer *map_command_buffer(const Ctx *context, uint64_t address) {
    auto span = horizon(context).arena.writable(address, sizeof(CommandBuffer));
    if (span.size() != sizeof(CommandBuffer))
        throw std::runtime_error("Invalid NVN command buffer");
    auto *buffer = reinterpret_cast<CommandBuffer *>(span.data());
    if (buffer->magic != CommandMagic) throw std::runtime_error("Invalid NVN command buffer");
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
    using Value = std::remove_reference_t<decltype(buffer.*Member)>;
    buffer.*Member = static_cast<Value>(context->x[1]);
    write_guest(context, context->x[0], buffer);
}

template<auto Member> void get_member(Ctx *context) {
    context->x[0] = static_cast<uint64_t>(load(context, context->x[0]).*Member);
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

constexpr uint64_t CmdOverflowBase = 0x3c00000000ull;
constexpr uint64_t CmdOverflowRingSize = 64ull * 1024 * 1024;
constexpr uint64_t CmdOverflowSlab = 1024 * 1024;

uint64_t alloc_cmd_overflow(Ctx *context, size_t bytes) {
    const uint64_t sz = (std::max<uint64_t>(bytes, 4096) + 4095ull) & ~4095ull;
    if (sz > CmdOverflowRingSize) throw std::runtime_error("NVN command overflow request exceeds ring capacity");
    auto &host = horizon(context);
    std::lock_guard lock(host.mutex);
    if (host.cmd_overflow_cursor + sz > CmdOverflowRingSize) host.cmd_overflow_cursor = 0;
    const uint64_t off = host.cmd_overflow_cursor;
    host.cmd_overflow_cursor += sz;
    if (host.cmd_overflow_cursor > host.cmd_overflow_committed) {
        const uint64_t want = (host.cmd_overflow_cursor + CmdOverflowSlab - 1) & ~(CmdOverflowSlab - 1);
        const uint64_t commit_end = std::min(want, CmdOverflowRingSize);
        const uint64_t commit_start = host.cmd_overflow_committed;
        if (commit_end > commit_start) {
            host.arena.commit(CmdOverflowBase + commit_start, commit_end - commit_start, GuestArena::State::Normal);
            host.cmd_overflow_committed = commit_end;
        }
    }
    return CmdOverflowBase + off;
}

void push_control(Ctx *context, uint64_t address, CommandBuffer &buffer, uint64_t entry) {
    // Keep a link slot after every non-final entry so AddControlMemory can
    // extend the current list, including when the game calls it directly.
    const auto needed = (entry & CTL_LAST ? 1 : 2) * sizeof(uint64_t);
    if (buffer.control_end - buffer.control_cursor < needed) {
        if (buffer.callback) request_memory(context, address, buffer, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_CONTROL_MEMORY, needed);
        if (buffer.control_end - buffer.control_cursor < needed) {
            // Host records are larger than Tegra pushbuffers: lend an overflow control block (matches hle_nvn.c).
            constexpr size_t grant = 16384;
            const uint64_t aligned = alloc_cmd_overflow(context, grant);
            if (buffer.recording && buffer.handle && buffer.control_cursor && buffer.control_cursor + 8 <= buffer.control_end) {
                write_guest(context, buffer.control_cursor, ctl_e(CTL_LINK, reinterpret_cast<const void *>(aligned), 0));
            }
            buffer.control_cursor = buffer.control_begin = aligned;
            buffer.control_end = aligned + grant;
        }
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
    const auto address = context->x[0];
    auto buffer = load(context, address);
    const auto pool_addr = context->x[1];
    const auto pool = pool_addr ? read_guest<Pool>(context, pool_addr) : Pool{};
    const auto offset = context->x[2], size = context->x[3];
    if (pool_addr && pool.magic != PoolMagic)
        throw std::runtime_error("NVN command allocation has invalid pool");
    uint64_t aligned = 0;
    uint64_t length = 0;
    if (pool_addr && offset < pool.size && size <= pool.size - offset && size >= 8) {
        const auto start = pool.storage + offset;
        const auto padding = (uint64_t(0) - start) & 7;
        if (size > padding && !horizon(context).arena.writable(start, size).empty()) {
            aligned = start + padding;
            length = (size - padding) & ~uint64_t(7);
        }
    }
    if (!aligned || length < sizeof(op_hdr)) {
        // Host records are larger than Tegra pushbuffers, so a game's pool may run short:
        // lend a host-backed overflow segment (matches hle_nvn.c hostseg_take).
        length = std::max<uint64_t>((size + 4095ull) & ~4095ull, 65536ull);
        aligned = alloc_cmd_overflow(context, static_cast<size_t>(length));
    }
    flush_chunk(context, address, buffer);
    close_chunk(buffer);
    buffer.command_cursor = buffer.command_begin = aligned;
    buffer.command_end = aligned + length;
    write_guest(context, address, buffer);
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
    auto *buf_ptr = map_command_buffer(context, address);
    if (!buf_ptr->recording) throw std::runtime_error("NVN command buffer is not recording");
    const auto length = (sizeof(op_hdr) + payload_size + 7) & ~size_t(7);
    if (buf_ptr->command_end - buf_ptr->command_cursor < length) [[unlikely]] {
        CommandBuffer buffer = *buf_ptr;
        if (buffer.callback && buffer.command_callback_enabled)
            request_memory(context, address, buffer, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, length);
        if (buffer.command_end - buffer.command_cursor < length) {
            const uint64_t grant = std::max<uint64_t>((length + 4095ull) & ~4095ull, 65536ull);
            const uint64_t aligned = alloc_cmd_overflow(context, static_cast<size_t>(grant));
            flush_chunk(context, address, buffer);
            close_chunk(buffer);
            buffer.command_cursor = buffer.command_begin = aligned;
            buffer.command_end = aligned + grant;
        }
        buf_ptr = map_command_buffer(context, address);
        *buf_ptr = buffer;
    }
    // Keep recorded fences individually addressable when the queue gathers a submission.
    const bool standalone = length > CTL_CHUNK_MAX || opcode == OP_FENCE_SYNC;
    if (standalone || (buf_ptr->chunk && buf_ptr->command_cursor - buf_ptr->chunk + length > CTL_CHUNK_MAX))
        close_chunk(*buf_ptr);
    if (buf_ptr->pending) {
        CommandBuffer buffer = *buf_ptr;
        flush_chunk(context, address, buffer);
        buf_ptr = map_command_buffer(context, address);
        *buf_ptr = buffer;
    }
    const op_hdr header{opcode, static_cast<uint32_t>(length)};
    const auto output = horizon(context).arena.writable(buf_ptr->command_cursor, length);
    if (output.size() != length) throw std::runtime_error("Invalid NVN command memory for record");
    std::memcpy(output.data(), &header, sizeof header);
    if (payload_size) std::memcpy(output.data() + sizeof header, payload, payload_size);
    const size_t pad = length - (sizeof header + payload_size);
    if (pad) std::memset(output.data() + sizeof header + payload_size, 0, pad);
    if (standalone) {
        buf_ptr->pending = ctl_e(CTL_CHUNK, reinterpret_cast<const void *>(buf_ptr->command_cursor), CTL_ONE);
    } else if (!buf_ptr->chunk) {
        buf_ptr->chunk = buf_ptr->command_cursor;
    }
    buf_ptr->command_cursor += length;
}

template<typename Payload> void record(Ctx *context, uint32_t opcode, const Payload &payload) {
    record_bytes(context, opcode, &payload, sizeof payload);
}

template<bool ReadChunkBytes = true, typename Visit>
void visit_pieces(Ctx *context, uint64_t cursor, Visit visit, size_t *ctl_bytes = nullptr) {
    std::array<uint64_t, 8> small_links{};
    size_t small_link_count = 0;
    std::unordered_set<uint64_t> extra_links;
    auto &arena = horizon(context).arena;
    for (;;) {
        if (!cursor || (cursor & 7)) throw std::runtime_error("Invalid NVN command handle");
        const auto entry = read_guest<uint64_t>(context, cursor);
        if (ctl_bytes) *ctl_bytes += sizeof(uint64_t);
        const auto address = reinterpret_cast<uintptr_t>(ctl_addr(entry));
        if (ctl_kind(entry) == CTL_LINK) {
            bool dup = false;
            for (size_t i = 0; i < small_link_count; ++i) {
                if (small_links[i] == address) { dup = true; break; }
            }
            if (!dup) {
                if (small_link_count < small_links.size()) {
                    small_links[small_link_count++] = address;
                } else {
                    dup = !extra_links.insert(address).second;
                }
            }
            if (entry & CTL_LAST || ctl_len(entry) || dup)
                throw std::runtime_error("Invalid link in NVN command list");
            cursor = address;
            continue;
        }
        if (ctl_kind(entry) != CTL_CHUNK) throw std::runtime_error("Invalid NVN command list entry");
        size_t length = ctl_len(entry);
        if constexpr (ReadChunkBytes) {
            if (length == CTL_ONE) {
                length = read_guest<op_hdr>(context, address).size;
                if (length < sizeof(op_hdr) || (length & 7))
                    throw std::runtime_error("Invalid NVN record size");
            }
            if (length) {
                const auto bytes = arena.readable_prefix(address, length);
                if (bytes.size() != length) throw std::runtime_error("Unmapped NVN command chunk");
                visit(entry & ~CTL_LAST, bytes);
            }
        } else {
            if (length) {
                visit(entry & ~CTL_LAST, std::span<const uint8_t>{});
            }
        }
        if (entry & CTL_LAST) return;
        cursor += sizeof(uint64_t);
    }
}

template<bool ReadChunkBytes = true, typename Visit>
void visit_handles(Ctx *context, uint64_t handles_addr, int32_t count,
                   Visit visit, size_t *ctl_bytes = nullptr) {
    if (count < 0) throw std::runtime_error("Invalid NVN command handle count");
    if (!count) return;
    const auto length = sizeof(uint64_t) * size_t(count);
    const auto handles = horizon(context).arena.readable_prefix(handles_addr, length);
    if (handles.size() != length) throw std::runtime_error("Invalid NVN command handle array");
    for (int32_t i = 0; i < count; ++i) {
        uint64_t handle;
        std::memcpy(&handle, handles.data() + sizeof(handle) * size_t(i), sizeof(handle));
        visit_pieces<ReadChunkBytes>(context, handle, visit, ctl_bytes);
    }
}

void call_commands(Ctx *context) {
    const auto address = context->x[0];
    auto *buf_ptr = map_command_buffer(context, address);
    if (!buf_ptr->recording) throw std::runtime_error("NVN command buffer is not recording");
    thread_local std::vector<uint64_t> pieces;
    pieces.clear();
    visit_handles<false>(context, context->x[2], static_cast<int32_t>(context->x[1]),
                         [&](uint64_t entry, auto) { pieces.push_back(entry); });
    if (pieces.empty()) return;
    CommandBuffer buffer = *buf_ptr;
    close_chunk(buffer);
    for (const auto entry : pieces) {
        flush_chunk(context, address, buffer);
        buffer.pending = entry;
    }
    *map_command_buffer(context, address) = buffer;
}

void copy_commands(Ctx *context) {
    const auto address = context->x[0];
    if (!load(context, address).recording) throw std::runtime_error("NVN command buffer is not recording");
    std::vector<uint8_t> commands;
    visit_handles(context, context->x[2], static_cast<int32_t>(context->x[1]), [&](uint64_t, auto bytes) {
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

// ---------- Render targets, clears, viewports, scissors, dynamic state ----------

void set_render_targets(Ctx *context) {
    const auto count = static_cast<int32_t>(context->x[1]);
    if (count < 0 || count > 8) throw std::runtime_error("Invalid NVN render target count");
    const auto colors_ptr = context->x[2];
    const auto cviews_ptr = context->x[3];
    const auto depth_ptr = context->x[4];
    const auto dview_ptr = context->x[5];

    constexpr size_t base_size = (sizeof(p_set_rt) + 7) & ~size_t(7);
    std::array<uint8_t, base_size + 9 * TexSnapSlot> buf{};
    p_set_rt rt{};
    rt.n = count;
    size_t snap_count = 0;

    auto snap_tex = [&](uint64_t guest_tex_addr) -> const tex_t * {
        if (!guest_tex_addr) return nullptr;
        const auto tex = read_guest<NvnTexture>(context, guest_tex_addr);
        if (tex.magic != TextureMagic) throw std::runtime_error("Invalid NVN render target texture");
        const size_t off = base_size + snap_count * TexSnapSlot;
        std::memcpy(buf.data() + off, &tex, sizeof tex);
        ++snap_count;
        // Encode 1-based snapshot index in pointer slot for portable replay decoding.
        return reinterpret_cast<const tex_t *>(uintptr_t(snap_count));
    };

    for (int32_t i = 0; i < count; ++i) {
        const uint64_t tex_addr = colors_ptr ? read_guest<uint64_t>(context, colors_ptr + size_t(i) * 8) : 0;
        rt.color[i] = snap_tex(tex_addr);
        if (cviews_ptr) {
            const uint64_t v_addr = read_guest<uint64_t>(context, cviews_ptr + size_t(i) * 8);
            if (v_addr) {
                rt.cview[i] = read_guest<view_t>(context, v_addr);
                rt.has_cview[i] = 1;
            }
        }
    }
    if (depth_ptr) {
        rt.depth = snap_tex(depth_ptr);
        if (dview_ptr) {
            rt.dview = read_guest<view_t>(context, dview_ptr);
            rt.has_dview = 1;
        }
    }
    std::memcpy(buf.data(), &rt, sizeof rt);
    record_bytes(context, OP_SET_RT, buf.data(), base_size + snap_count * TexSnapSlot);
}

void clear_color(Ctx *context) {
    p_clear_color payload{};
    payload.index = static_cast<int32_t>(context->x[1]);
    payload.mask = static_cast<int32_t>(context->x[3]);
    const auto color = read_guest<std::array<float, 4>>(context, context->x[2]);
    std::copy(color.begin(), color.end(), payload.rgba);
    record(context, OP_CLEAR_COLOR, payload);
}

void clear_color_int(Ctx *context) {
    // Integer clear carries raw 32-bit values in rgba slots.
    p_clear_color payload{};
    payload.index = static_cast<int32_t>(context->x[1]);
    payload.mask = static_cast<int32_t>(context->x[3]);
    const auto color = read_guest<std::array<uint32_t, 4>>(context, context->x[2]);
    std::memcpy(payload.rgba, color.data(), sizeof payload.rgba);
    record(context, OP_CLEAR_COLOR, payload);
}

void clear_depth_stencil(Ctx *context) {
    p_clear_ds payload{};
    payload.depth = context->v[0].f[0];
    payload.depth_mask = static_cast<int32_t>(context->x[1] & 0xff);
    payload.stencil = static_cast<int32_t>(context->x[2]);
    payload.stencil_mask = static_cast<int32_t>(context->x[3]);
    record(context, OP_CLEAR_DS, payload);
}

void set_viewport(Ctx *context) {
    const auto buffer = load(context, context->x[0]);
    const uint32_t origin = buffer.device ? read_guest<Device>(context, buffer.device).origin : 0;
    p_viewports payload{};
    payload.first = 0;
    payload.n = 1;
    payload.v[0][0] = static_cast<float>(static_cast<int32_t>(context->x[1]));
    payload.v[0][1] = static_cast<float>(static_cast<int32_t>(context->x[2]));
    payload.v[0][2] = static_cast<float>(static_cast<int32_t>(context->x[3]));
    payload.v[0][3] = static_cast<float>(static_cast<int32_t>(context->x[4]));
    payload.origin = static_cast<int32_t>(1 + origin);
    record_bytes(context, OP_VIEWPORTS, &payload, offsetof(p_viewports, v) + sizeof(payload.v[0]));
}

void set_viewports(Ctx *context) {
    const auto first = static_cast<int32_t>(context->x[1]);
    const auto count = static_cast<int32_t>(context->x[2]);
    if (first < 0 || count < 0 || count > 16 || first + count > 16)
        throw std::runtime_error("Invalid NVN viewports range");
    if (!count) return;
    const auto buffer = load(context, context->x[0]);
    const uint32_t origin = buffer.device ? read_guest<Device>(context, buffer.device).origin : 0;
    const size_t bytes = size_t(count) * 4 * sizeof(float);
    const auto input = horizon(context).arena.readable_prefix(context->x[3], bytes);
    if (input.size() != bytes) throw std::runtime_error("Invalid NVN viewports array");
    p_viewports payload{};
    payload.first = first;
    payload.n = count;
    for (int32_t i = 0; i < count; ++i)
        std::memcpy(payload.v[i], input.data() + size_t(i) * 16, 16);
    payload.origin = static_cast<int32_t>(1 + origin);
    record_bytes(context, OP_VIEWPORTS, &payload, offsetof(p_viewports, v) + size_t(count) * sizeof(payload.v[0]));
}

void set_viewport_swizzles(Ctx *context) {
    const auto first = static_cast<int32_t>(context->x[1]);
    const auto count = static_cast<int32_t>(context->x[2]);
    if (first < 0 || count < 0 || count > 16 || first + count > 16)
        throw std::runtime_error("Invalid NVN viewport swizzles range");
    if (!count) return;
    const size_t bytes = size_t(count) * 4 * sizeof(uint32_t);
    const auto input = horizon(context).arena.readable_prefix(context->x[3], bytes);
    if (input.size() != bytes) throw std::runtime_error("Invalid NVN viewport swizzles array");
    p_vp_swizzle payload{};
    payload.first = first;
    payload.n = count;
    constexpr uint8_t id[4] = {0, 2, 4, 6};
    for (int32_t i = 0; i < count; ++i) {
        uint32_t sw[4];
        std::memcpy(sw, input.data() + size_t(i) * 16, 16);
        for (int c = 0; c < 4; ++c) payload.sw[i][c] = static_cast<uint8_t>((sw[c] & 0xff) ^ id[c]);
    }
    record_bytes(context, OP_VP_SWIZZLE, &payload, offsetof(p_vp_swizzle, sw) + size_t(count) * 4);
}

void set_scissor(Ctx *context) {
    const p_scissor payload{static_cast<int32_t>(context->x[1]), static_cast<int32_t>(context->x[2]),
                            static_cast<int32_t>(context->x[3]), static_cast<int32_t>(context->x[4])};
    record(context, OP_SCISSOR, payload);
}

void set_scissors(Ctx *context) {
    const auto first = static_cast<int32_t>(context->x[1]);
    const auto count = static_cast<int32_t>(context->x[2]);
    if (first != 0 || count <= 0) return;
    const auto rect = read_guest<std::array<int32_t, 4>>(context, context->x[3]);
    const p_scissor payload{rect[0], rect[1], rect[2], rect[3]};
    record(context, OP_SCISSOR, payload);
}

void set_depth_range(Ctx *context) {
    record(context, OP_DEPTH_RANGE, p_depth_range{context->v[0].f[0], context->v[1].f[0]});
}

void set_depth_ranges(Ctx *context) {
    const auto first = static_cast<int32_t>(context->x[1]);
    const auto count = static_cast<int32_t>(context->x[2]);
    if (first != 0 || count <= 0) return;
    const auto pair = read_guest<std::array<float, 2>>(context, context->x[3]);
    record(context, OP_DEPTH_RANGE, p_depth_range{pair[0], pair[1]});
}

void set_depth_clamp(Ctx *context) {
    record(context, OP_DEPTH_CLAMP, p_depth_clamp{static_cast<int32_t>(context->x[1] & 0xff)});
}

template<int32_t Which> void set_stencil(Ctx *context) {
    p_stencil payload{};
    payload.face = static_cast<int32_t>(context->x[1]);
    payload.which = Which;
    const auto val = static_cast<int32_t>(context->x[2]);
    if constexpr (Which == 0) payload.value_mask = val;
    else if constexpr (Which == 1) payload.mask = val;
    else payload.ref = val;
    record(context, OP_STENCIL, payload);
}

void set_polygon_offset_clamp(Ctx *context) {
    record(context, OP_POLY_OFFSET, p_poly_offset{context->v[0].f[0], context->v[1].f[0], context->v[2].f[0]});
}

void set_blend_color(Ctx *context) {
    p_blend_color payload{};
    const auto rgba = read_guest<std::array<float, 4>>(context, context->x[1]);
    std::copy(rgba.begin(), rgba.end(), payload.rgba);
    record(context, OP_BLEND_COLOR, payload);
}

void set_alpha_ref(Ctx *context) { record(context, OP_ALPHA_REF, p_alpha_ref{context->v[0].f[0]}); }
void set_line_width(Ctx *context) { record(context, OP_LINE_WIDTH, p_line_width{context->v[0].f[0]}); }
void set_point_size(Ctx *context) { record(context, OP_POINT_SIZE, p_point_size{context->v[0].f[0]}); }
void set_patch_size(Ctx *context) { record(context, OP_PATCH_SIZE, p_patch_size{static_cast<int32_t>(context->x[1])}); }
void set_rasterizer_discard(Ctx *context) {
    record(context, OP_RAST_DISCARD, p_rast_discard{static_cast<int32_t>(context->x[1] & 0xff)});
}
void set_primitive_restart(Ctx *context) {
    record(context, OP_PRIM_RESTART, p_prim_restart{static_cast<uint32_t>(context->x[1] & 0xff),
                                                    static_cast<uint32_t>(context->x[2])});
}
void set_render_enable(Ctx *context) {
    record(context, OP_RENDER_COND, p_render_cond{(context->x[1] & 0xff) ? 2 : 3, 0, 0});
}
void set_render_enable_conditional(Ctx *context) {
    record(context, OP_RENDER_COND, p_render_cond{static_cast<int32_t>(context->x[1]) & 1, 0, context->x[2]});
}

// ---------- Pipeline & vertex state ----------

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

void bind_program(Ctx *context) {
    p_bind_program payload{};
    const uint64_t prog_addr = context->x[1];
    uint64_t prog_id = prog_addr;
    if (prog_addr) {
        const auto prefix = horizon(context).arena.readable_prefix(prog_addr, sizeof(GuestProgramHeader));
        if (prefix.size() == sizeof(GuestProgramHeader)) {
            GuestProgramHeader hdr{};
            std::memcpy(&hdr, prefix.data(), sizeof hdr);
            if (hdr.magic == ProgramMagic && hdr.serial) prog_id = hdr.serial;
        }
    }
    payload.prog = reinterpret_cast<const prog_t *>(prog_id);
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

// ---------- Pools, UBOs, SSBOs, Textures, Samplers, Images ----------

template<uint32_t Opcode> void set_descriptor_pool(Ctx *context) {
    p_set_pool payload{};
    payload.pool = reinterpret_cast<const dpool_t *>(context->x[1]);
    record(context, Opcode, payload);
}

void record_ubo(Ctx *context, int32_t stage, int32_t index, uint64_t addr, uint64_t size) {
    if (size <= UINT32_MAX && stage >= 0 && stage < 16 && index >= 0 && index < 64) {
        record(context, OP_BIND_UBO_SMALL, p_bind_ubo_small{uint16_t(stage), uint16_t(index), uint32_t(size), addr});
    } else {
        record(context, OP_BIND_UBO, p_bind_buf{stage, index, addr, size});
    }
}

void bind_uniform_buffer(Ctx *context) {
    record_ubo(context, static_cast<int32_t>(context->x[1]), static_cast<int32_t>(context->x[2]),
               context->x[3], context->x[4]);
}

template<bool Uniform, bool Deferred = false> void bind_buffers_range(Ctx *context) {
    const auto stage = static_cast<int32_t>(context->x[1]);
    const auto first = static_cast<int32_t>(context->x[2]);
    const auto count = static_cast<int32_t>(context->x[3]);
    const auto src = context->x[4];
    if (count <= 0) return;
    if (count > 32) throw std::runtime_error("Invalid NVN buffer binding count");
    if constexpr (Deferred) {
        // Encode deferred NVNbufferRange[] pointer in OP_BIND_UBO/OP_BIND_SSBO with stage bit 0x10000
        // so the replay layer reads guest memory at submit/execution time rather than record time.
        record(context, Uniform ? OP_BIND_UBO : OP_BIND_SSBO,
               p_bind_buf{stage | 0x10000, first, src, static_cast<uint64_t>(count)});
        return;
    }
    const size_t bytes = size_t(count) * sizeof(NVNbufferRange);
    const auto input = horizon(context).arena.readable_prefix(src, bytes);
    if (input.size() != bytes) throw std::runtime_error("Invalid NVN buffer binding list");
    for (int32_t i = 0; i < count; ++i) {
        NVNbufferRange range{};
        std::memcpy(&range, input.data() + size_t(i) * sizeof range, sizeof range);
        if constexpr (Uniform) record_ubo(context, stage, first + i, range.address, range.size);
        else record(context, OP_BIND_SSBO, p_bind_buf{stage, first + i, range.address, range.size});
    }
}

void bind_storage_buffer(Ctx *context) {
    record(context, OP_BIND_SSBO, p_bind_buf{static_cast<int32_t>(context->x[1]),
                                             static_cast<int32_t>(context->x[2]),
                                             context->x[3], context->x[4]});
}

void bind_texture(Ctx *context) {
    const uint64_t handle = ui_icons_bind_handle(context->x[3]);
    record(context, OP_BIND_TEX1, p_bind_tex1{static_cast<int32_t>(context->x[1]),
                                              static_cast<int32_t>(context->x[2]),
                                              handle});
}

template<uint32_t Opcode, int32_t SlotBias, bool Deferred> void bind_handle_array(Ctx *context) {
    const auto stage = static_cast<int32_t>(context->x[1]);
    const auto first = static_cast<int32_t>(context->x[2]) + SlotBias;
    const auto count = static_cast<int32_t>(context->x[3]);
    const auto src = context->x[4];
    if (count <= 0) return;
    if (count > 32) throw std::runtime_error("Invalid NVN handle binding count");
    const bool keep_copied_prompt = (Opcode == OP_BIND_TEX && Deferred && ui_icons_prompt_active());
    p_bind_handles payload{};
    payload.stage = stage;
    payload.first = first;
    payload.n = count;
    payload.defer = (Deferred && !keep_copied_prompt) ? 1 : 0;
    payload.src = (Deferred && !keep_copied_prompt) ? src : 0;
    const size_t bytes = size_t(count) * sizeof(uint64_t);
    const auto input = horizon(context).arena.readable_prefix(src, bytes);
    if (input.size() == bytes) {
        std::memcpy(payload.h, input.data(), bytes);
        if constexpr (Opcode == OP_BIND_TEX) ui_icons_bind_handles(payload.h, count);
    } else if (!Deferred) {
        throw std::runtime_error("Invalid NVN handle array");
    }
    record_bytes(context, Opcode, &payload, offsetof(p_bind_handles, h) + bytes);
}

template<uint32_t Opcode, int32_t SlotBias> void bind_single_handle(Ctx *context) {
    p_bind_handles payload{};
    payload.stage = static_cast<int32_t>(context->x[1]);
    payload.first = static_cast<int32_t>(context->x[2]) + SlotBias;
    payload.n = 1;
    uint64_t h = context->x[3];
    if constexpr (Opcode == OP_BIND_TEX) h = ui_icons_bind_handle(h);
    payload.h[0] = h;
    record_bytes(context, Opcode, &payload, offsetof(p_bind_handles, h) + sizeof(uint64_t));
}

void update_uniform_buffer(Ctx *context) {
    const auto buf = context->x[1];
    const auto off = static_cast<int64_t>(context->x[3]);
    const auto n = context->x[4];
    const auto data_addr = context->x[5];
    if (!n) return;
    const auto input = horizon(context).arena.readable_prefix(data_addr, n);
    if (input.size() != n) throw std::runtime_error("Invalid NVN UpdateUniformBuffer data");
    std::vector<uint8_t> payload(16 + n);
    const uint64_t dst = buf + static_cast<uint64_t>(off);
    std::memcpy(payload.data(), &dst, 8);
    std::memcpy(payload.data() + 8, &n, 8);
    std::memcpy(payload.data() + 16, input.data(), n);
    record_bytes(context, OP_UPDATE_UB, payload.data(), payload.size());
}

// ---------- Draws & Compute ----------

void draw_arrays(Ctx *context) {
    p_draw payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.first = static_cast<int32_t>(context->x[2]);
    payload.count = static_cast<int32_t>(context->x[3]);
    payload.instances = 1;
    record_bytes(context, OP_DRAW, &payload, offsetof(p_draw, ind));
}

void draw_arrays_instanced(Ctx *context) {
    p_draw payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.first = static_cast<int32_t>(context->x[2]);
    payload.count = static_cast<int32_t>(context->x[3]);
    payload.base_instance = static_cast<int32_t>(context->x[4]);
    payload.instances = static_cast<int32_t>(context->x[5]);
    record_bytes(context, OP_DRAW, &payload, offsetof(p_draw, ind));
}

void draw_arrays_indirect(Ctx *context) {
    p_draw payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.instances = 1;
    payload.ind = context->x[2];
    record(context, OP_DRAW, payload);
}

void draw_elements(Ctx *context) {
    p_draw_idx payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.itype = static_cast<int32_t>(context->x[2]);
    payload.count = static_cast<int32_t>(context->x[3]);
    payload.instances = 1;
    payload.ibuf = context->x[4];
    record_bytes(context, OP_DRAW_IDX, &payload, offsetof(p_draw_idx, ind));
}

void draw_elements_base_vertex(Ctx *context) {
    p_draw_idx payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.itype = static_cast<int32_t>(context->x[2]);
    payload.count = static_cast<int32_t>(context->x[3]);
    payload.ibuf = context->x[4];
    payload.base_vertex = static_cast<int32_t>(context->x[5]);
    payload.instances = 1;
    record_bytes(context, OP_DRAW_IDX, &payload, offsetof(p_draw_idx, ind));
}

void draw_elements_instanced(Ctx *context) {
    p_draw_idx payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.itype = static_cast<int32_t>(context->x[2]);
    payload.count = static_cast<int32_t>(context->x[3]);
    payload.ibuf = context->x[4];
    payload.base_vertex = static_cast<int32_t>(context->x[5]);
    payload.base_instance = static_cast<int32_t>(context->x[6]);
    payload.instances = static_cast<int32_t>(context->x[7]);
    record_bytes(context, OP_DRAW_IDX, &payload, offsetof(p_draw_idx, ind));
}

void draw_elements_indirect(Ctx *context) {
    p_draw_idx payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.itype = static_cast<int32_t>(context->x[2]);
    payload.ibuf = context->x[3];
    payload.ind = context->x[4];
    payload.instances = 1;
    record(context, OP_DRAW_IDX, payload);
}

void multi_draw_arrays_indirect_count(Ctx *context) {
    p_multi_draw payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.itype = -1;
    payload.ind = context->x[2];
    payload.cnt = context->x[3];
    payload.max = static_cast<int32_t>(context->x[4]);
    payload.stride = static_cast<int64_t>(context->x[5]);
    record(context, OP_MULTI_DRAW, payload);
}

void multi_draw_elements_indirect_count(Ctx *context) {
    p_multi_draw payload{};
    payload.prim = static_cast<int32_t>(context->x[1]);
    payload.itype = static_cast<int32_t>(context->x[2]);
    payload.ibuf = context->x[3];
    payload.ind = context->x[4];
    payload.cnt = context->x[5];
    payload.max = static_cast<int32_t>(context->x[6]);
    payload.stride = static_cast<int64_t>(context->x[7]);
    record(context, OP_MULTI_DRAW, payload);
}

void dispatch_compute(Ctx *context) {
    p_dispatch payload{};
    payload.x = static_cast<int32_t>(context->x[1]);
    payload.y = static_cast<int32_t>(context->x[2]);
    payload.z = static_cast<int32_t>(context->x[3]);
    payload.caller = context->x[30];
    record(context, OP_DISPATCH, payload);
}

void dispatch_compute_indirect(Ctx *context) {
    p_dispatch payload{};
    payload.caller = context->x[30];
    payload.ind = context->x[1];
    record(context, OP_DISPATCH, payload);
}

void draw_texture(Ctx *context) {
    p_draw_tex payload{};
    payload.h = context->x[1];
    payload.d = read_guest<NVNdrawTextureRegion>(context, context->x[2]);
    payload.s = read_guest<NVNdrawTextureRegion>(context, context->x[3]);
    record(context, OP_DRAW_TEX, payload);
}

// ---------- Copies, Clears, Barriers, Events, Sync, Counters ----------

void copy_buffer_to_buffer(Ctx *context) {
    struct { uint64_t src, dst, size; } payload{context->x[1], context->x[2], context->x[3]};
    record(context, OP_COPY_B2B, payload);
}

template<uint32_t Opcode, bool BufferToTexture> void copy_buffer_texture(Ctx *context) {
    const auto cb = load(context, context->x[0]);
    const uint64_t buf_addr = BufferToTexture ? context->x[1] : context->x[4];
    const uint64_t tex_addr = BufferToTexture ? context->x[2] : context->x[1];
    const uint64_t view_addr = BufferToTexture ? context->x[3] : context->x[2];
    const uint64_t region_addr = BufferToTexture ? context->x[4] : context->x[3];
    const int32_t flags = static_cast<int32_t>(context->x[5]);

    constexpr size_t base = (sizeof(p_copy_b2t) + 7) & ~size_t(7);
    const bool has_strides = cb.copy_row_stride != 0 || cb.copy_image_stride != 0;
    std::array<uint8_t, base + TexSnapSlot + sizeof(p_copy_strides)> out{};
    p_copy_b2t payload{};
    payload.src = buf_addr;
    payload.tex = reinterpret_cast<const tex_t *>(uintptr_t(1));
    if (view_addr) {
        payload.view = read_guest<view_t>(context, view_addr);
        payload.has_view = 1;
    }
    payload.r = read_guest<NVNcopyRegion>(context, region_addr);
    payload.flags = flags;
    const auto tex = read_guest<NvnTexture>(context, tex_addr);
    if (tex.magic != TextureMagic) throw std::runtime_error("Invalid NVN texture in buffer-texture copy");
    std::memcpy(out.data(), &payload, sizeof payload);
    std::memcpy(out.data() + base, &tex, sizeof tex);
    size_t total = base + TexSnapSlot;
    if (has_strides) {
        const p_copy_strides cs{cb.copy_row_stride, cb.copy_image_stride};
        std::memcpy(out.data() + total, &cs, sizeof cs);
        total += sizeof cs;
    }
    record_bytes(context, Opcode, out.data(), total);
}

void copy_texture_to_texture(Ctx *context) {
    constexpr size_t base = (sizeof(p_copy_t2t) + 7) & ~size_t(7);
    std::array<uint8_t, base + 2 * TexSnapSlot> out{};
    p_copy_t2t payload{};
    payload.src = reinterpret_cast<const tex_t *>(uintptr_t(1));
    payload.dst = reinterpret_cast<const tex_t *>(uintptr_t(2));
    if (context->x[2]) { payload.sv = read_guest<view_t>(context, context->x[2]); payload.has_sv = 1; }
    payload.sr = read_guest<NVNcopyRegion>(context, context->x[3]);
    if (context->x[5]) { payload.dv = read_guest<view_t>(context, context->x[5]); payload.has_dv = 1; }
    payload.dr = read_guest<NVNcopyRegion>(context, context->x[6]);
    payload.flags = static_cast<int32_t>(context->x[7]);
    const auto src_tex = read_guest<NvnTexture>(context, context->x[1]);
    const auto dst_tex = read_guest<NvnTexture>(context, context->x[4]);
    if (src_tex.magic != TextureMagic || dst_tex.magic != TextureMagic)
        throw std::runtime_error("Invalid NVN texture in texture-to-texture copy");
    std::memcpy(out.data(), &payload, sizeof payload);
    std::memcpy(out.data() + base, &src_tex, sizeof src_tex);
    std::memcpy(out.data() + base + TexSnapSlot, &dst_tex, sizeof dst_tex);
    record_bytes(context, OP_COPY_T2T, out.data(), out.size());
}

void downsample(Ctx *context) {
    constexpr size_t base = (sizeof(p_copy_t2t) + 7) & ~size_t(7);
    std::array<uint8_t, base + 2 * TexSnapSlot> out{};
    const auto src_tex = read_guest<NvnTexture>(context, context->x[1]);
    const auto dst_tex = read_guest<NvnTexture>(context, context->x[2]);
    if (src_tex.magic != TextureMagic || dst_tex.magic != TextureMagic)
        throw std::runtime_error("Invalid NVN texture in downsample");
    p_copy_t2t payload{};
    payload.src = reinterpret_cast<const tex_t *>(uintptr_t(1));
    payload.dst = reinterpret_cast<const tex_t *>(uintptr_t(2));
    payload.sr = {0, 0, 0, int(src_tex.state.description.width), int(src_tex.state.description.height), 1};
    payload.dr = {0, 0, 0, int(dst_tex.state.description.width), int(dst_tex.state.description.height), 1};
    payload.flags = DM_COPY_RESOLVE;
    std::memcpy(out.data(), &payload, sizeof payload);
    std::memcpy(out.data() + base, &src_tex, sizeof src_tex);
    std::memcpy(out.data() + base + TexSnapSlot, &dst_tex, sizeof dst_tex);
    record_bytes(context, OP_COPY_T2T, out.data(), out.size());
}

void clear_buffer(Ctx *context) {
    record(context, OP_CLEAR_BUF, p_clear_buf{context->x[1], context->x[2], static_cast<uint32_t>(context->x[3]), 0});
}

template<bool IsUint> void clear_texture(Ctx *context) {
    constexpr size_t base = (sizeof(p_clear_tex) + 7) & ~size_t(7);
    std::array<uint8_t, base + TexSnapSlot> out{};
    p_clear_tex payload{};
    payload.tex = reinterpret_cast<const tex_t *>(uintptr_t(1));
    if (context->x[2]) { payload.view = read_guest<view_t>(context, context->x[2]); payload.has_view = 1; }
    payload.is_uint = IsUint ? 1 : 0;
    payload.r = read_guest<NVNcopyRegion>(context, context->x[3]);
    const auto color = read_guest<std::array<uint32_t, 4>>(context, context->x[4]);
    std::memcpy(payload.c.u, color.data(), sizeof payload.c.u);
    payload.mask = static_cast<int32_t>(context->x[5]);
    const auto tex = read_guest<NvnTexture>(context, context->x[1]);
    if (tex.magic != TextureMagic) throw std::runtime_error("Invalid NVN texture in ClearTexture");
    std::memcpy(out.data(), &payload, sizeof payload);
    std::memcpy(out.data() + base, &tex, sizeof tex);
    record_bytes(context, OP_CLEAR_TEX, out.data(), out.size());
}

void barrier(Ctx *context) {
    struct { int32_t bits, pad; } payload{static_cast<int32_t>(context->x[1]), 0};
    record(context, OP_BARRIER, payload);
}

void fence_sync(Ctx *context) {
    const uint64_t sync_addr = context->x[1];
    record(context, OP_FENCE_SYNC, sync_addr);
}

void wait_sync(Ctx *context) {
    const uint64_t sync_addr = context->x[1];
    record(context, OP_WAIT_SYNC, sync_addr);
}

void signal_event(Ctx *context) {
    const auto ev = read_guest<GuestEventHeader>(context, context->x[1]);
    if (ev.magic != EventMagic) throw std::runtime_error("Invalid NVN event in SignalEvent");
    struct { uint64_t addr; uint32_t mode, value; } payload{
        ev.value_addr, static_cast<uint32_t>(context->x[2]), static_cast<uint32_t>(context->x[5])};
    record(context, OP_SIGNAL_EVENT, payload);
}

void wait_event(Ctx *context) {
    const auto ev = read_guest<GuestEventHeader>(context, context->x[1]);
    if (ev.magic != EventMagic) throw std::runtime_error("Invalid NVN event in WaitEvent");
    struct { uint64_t addr; uint32_t mode, value; } payload{
        ev.value_addr, static_cast<uint32_t>(context->x[2]), static_cast<uint32_t>(context->x[3])};
    record(context, OP_WAIT_EVENT, payload);
}

void reset_counter(Ctx *context) {
    const uint64_t type = context->x[1];
    record(context, OP_RESET_COUNTER, type);
}

void report_counter(Ctx *context) {
    struct { uint64_t type, addr; } payload{context->x[1], context->x[2]};
    record(context, OP_REPORT_COUNTER, payload);
}

void report_value(Ctx *context) {
    // Matches hle_nvn.c: ReportValue writes a 32-bit value to the buffer address in stream order.
    struct { uint64_t addr; uint32_t mode, value; } payload{
        context->x[2], uint32_t(NVN_EVENT_SIGNAL_MODE_WRITE), static_cast<uint32_t>(context->x[1])};
    record(context, OP_SIGNAL_EVENT, payload);
}

void bind_tf_buffer(Ctx *context) {
    record(context, OP_TF_BIND, p_tf_bind{static_cast<int32_t>(context->x[1]), 0, context->x[2], context->x[3]});
}

void bind_tf_buffers(Ctx *context) {
    const auto first = static_cast<int32_t>(context->x[1]);
    const auto count = static_cast<int32_t>(context->x[2]);
    if (count <= 0 || count > 4) return;
    const size_t bytes = size_t(count) * sizeof(NVNbufferRange);
    const auto input = horizon(context).arena.readable_prefix(context->x[3], bytes);
    if (input.size() != bytes) return;
    for (int32_t i = 0; i < count; ++i) {
        NVNbufferRange r{};
        std::memcpy(&r, input.data() + size_t(i) * sizeof r, sizeof r);
        record(context, OP_TF_BIND, p_tf_bind{first + i, 0, r.address, r.size});
    }
}

template<int32_t What> void tf_state(Ctx *context) {
    const uint64_t ctl = (What == 0) ? 0 : context->x[1];
    record(context, OP_TF_STATE, p_tf_state{What, 0, ctl});
}

void downsample_view(Ctx *context) {
    constexpr size_t base = (sizeof(p_copy_t2t) + 7) & ~size_t(7);
    std::array<uint8_t, base + 2 * TexSnapSlot> out{};
    const auto src_tex = read_guest<NvnTexture>(context, context->x[1]);
    const auto dst_tex = read_guest<NvnTexture>(context, context->x[3]);
    if (src_tex.magic != TextureMagic || dst_tex.magic != TextureMagic)
        throw std::runtime_error("Invalid NVN texture in downsample view");
    p_copy_t2t payload{};
    payload.src = reinterpret_cast<const tex_t *>(uintptr_t(1));
    payload.dst = reinterpret_cast<const tex_t *>(uintptr_t(2));
    if (context->x[2]) { payload.sv = read_guest<view_t>(context, context->x[2]); payload.has_sv = 1; }
    if (context->x[4]) { payload.dv = read_guest<view_t>(context, context->x[4]); payload.has_dv = 1; }
    payload.sr = {0, 0, 0, int(src_tex.state.description.width), int(src_tex.state.description.height), 1};
    payload.dr = {0, 0, 0, int(dst_tex.state.description.width), int(dst_tex.state.description.height), 1};
    payload.flags = DM_COPY_RESOLVE;
    std::memcpy(out.data(), &payload, sizeof payload);
    std::memcpy(out.data() + base, &src_tex, sizeof src_tex);
    std::memcpy(out.data() + base + TexSnapSlot, &dst_tex, sizeof dst_tex);
    record_bytes(context, OP_COPY_T2T, out.data(), out.size());
}

void draw_transform_feedback(Ctx *context) {
    p_draw draw{};
    draw.prim = static_cast<int32_t>(context->x[1]);
    draw.instances = 1;
    draw.ind = context->x[2] + 16;
    record(context, OP_DRAW, draw);
}

void noop_command(Ctx *) {}

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnCommandBufferInitialize", initialize},
    {"nvnCommandBufferFinalize", finalize},
    {"nvnCommandBufferSetDebugLabel", noop_command},
    {"nvnCommandBufferSetShaderScratchMemory", noop_command},   // host GPU allocates its own scratch
    {"nvnCommandBufferInsertDebugMarker", noop_command},
    {"nvnCommandBufferInsertDebugMarkerStatic", noop_command},
    {"nvnCommandBufferInsertDebugMarkerDynamic", noop_command},
    {"nvnCommandBufferDiscardColor", noop_command},
    {"nvnCommandBufferDiscardDepthStencil", noop_command},
    {"nvnCommandBufferSetSubpixelPrecisionBias", noop_command},
    {"nvnCommandBufferSaveZCullData", noop_command},
    {"nvnCommandBufferRestoreZCullData", noop_command},
    {"nvnCommandBufferSetStencilCullCriteria", noop_command},
    {"nvnCommandBufferSetColorReductionEnable", noop_command},
    {"nvnCommandBufferSetColorReductionThresholds", noop_command},
    {"nvnCommandBufferOverrideSubtileSize", noop_command},
    {"nvnCommandBufferSetZCullZF32CompressionEnable", noop_command},
    {"nvnCommandBufferSetControlMemoryCallbackEnabled", noop_command},
    {"nvnCommandBufferBindCoverageModulationTable", noop_command},
    {"nvnCommandBufferInsertCheckpointDynamic", noop_command},
    {"nvnCommandBufferInsertCheckpointStatic", noop_command},
    {"nvnCommandBufferResolveDepthBuffer", noop_command},
    {"nvnCommandBufferSetInnerTessellationLevels", noop_command},
    {"nvnCommandBufferSetOuterTessellationLevels", noop_command},
    {"nvnCommandBufferSetProgramSubroutines", noop_command},
    {"nvnCommandBufferSetProvokingVertexMode", noop_command},
    {"nvnCommandBufferDownsampleTextureView", downsample_view},
    {"nvnCommandBufferTiledDownsampleTextureView", downsample_view},
    {"nvnCommandBufferDrawTransformFeedback", draw_transform_feedback},
    {"nvnCommandBufferPushDebugGroup", noop_command},
    {"nvnCommandBufferPushDebugGroupDynamic", noop_command},
    {"nvnCommandBufferPushDebugGroupStatic", noop_command},
    {"nvnCommandBufferPopDebugGroup", noop_command},
    {"nvnCommandBufferPopDebugGroupId", noop_command},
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
    {"nvnCommandBufferSetCopyRowStride", set_member<&CommandBuffer::copy_row_stride>},
    {"nvnCommandBufferSetCopyImageStride", set_member<&CommandBuffer::copy_image_stride>},
    {"nvnCommandBufferGetCopyRowStride", get_member<&CommandBuffer::copy_row_stride>},
    {"nvnCommandBufferGetCopyImageStride", get_member<&CommandBuffer::copy_image_stride>},
    {"nvnCommandBufferBeginRecording", begin},
    {"nvnCommandBufferEndRecording", end},
    {"nvnCommandBufferIsRecording", get_member<&CommandBuffer::recording>},
    {"nvnCommandBufferCallCommands", call_commands},
    {"nvnCommandBufferCopyCommands", copy_commands},
    {"nvnCommandBufferSetRenderTargets", set_render_targets},
    {"nvnCommandBufferClearColor", clear_color},
    {"nvnCommandBufferClearColori", clear_color_int},
    {"nvnCommandBufferClearColorui", clear_color_int},
    {"nvnCommandBufferClearDepthStencil", clear_depth_stencil},
    {"nvnCommandBufferSetViewport", set_viewport},
    {"nvnCommandBufferSetViewports", set_viewports},
    {"nvnCommandBufferSetViewportSwizzles", set_viewport_swizzles},
    {"nvnCommandBufferSetScissor", set_scissor},
    {"nvnCommandBufferSetScissors", set_scissors},
    {"nvnCommandBufferSetDepthRange", set_depth_range},
    {"nvnCommandBufferSetDepthRanges", set_depth_ranges},
    {"nvnCommandBufferSetDepthBounds", noop_command},
    {"nvnCommandBufferSetDepthClamp", set_depth_clamp},
    {"nvnCommandBufferSetStencilValueMask", set_stencil<0>},
    {"nvnCommandBufferSetStencilMask", set_stencil<1>},
    {"nvnCommandBufferSetStencilRef", set_stencil<2>},
    {"nvnCommandBufferSetPolygonOffsetClamp", set_polygon_offset_clamp},
    {"nvnCommandBufferSetBlendColor", set_blend_color},
    {"nvnCommandBufferSetAlphaRef", set_alpha_ref},
    {"nvnCommandBufferSetLineWidth", set_line_width},
    {"nvnCommandBufferSetPointSize", set_point_size},
    {"nvnCommandBufferSetPatchSize", set_patch_size},
    {"nvnCommandBufferSetRasterizerDiscard", set_rasterizer_discard},
    {"nvnCommandBufferSetPrimitiveRestart", set_primitive_restart},
    {"nvnCommandBufferSetRenderEnable", set_render_enable},
    {"nvnCommandBufferSetRenderEnableConditional", set_render_enable_conditional},
    {"nvnCommandBufferSetSampleMask", noop_command},
    {"nvnCommandBufferSetTiledCacheAction", noop_command},
    {"nvnCommandBufferSetTiledCacheTileSize", noop_command},
    {"nvnCommandBufferSetConservativeRasterEnable", noop_command},
    {"nvnCommandBufferSetConservativeRasterDilate", noop_command},
    {"nvnCommandBufferSetTexturePool", set_descriptor_pool<OP_SET_TEX_POOL>},
    {"nvnCommandBufferSetSamplerPool", set_descriptor_pool<OP_SET_SAMP_POOL>},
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
    {"nvnCommandBufferBindUniformBuffer", bind_uniform_buffer},
    {"nvnCommandBufferBindUniformBuffers", bind_buffers_range<true, false>},
    {"nvnCommandBufferBindUniformBuffersDeferred", bind_buffers_range<true, true>},
    {"nvnCommandBufferBindStorageBuffer", bind_storage_buffer},
    {"nvnCommandBufferBindStorageBuffers", bind_buffers_range<false, false>},
    {"nvnCommandBufferBindStorageBuffersDeferred", bind_buffers_range<false, true>},
    {"nvnCommandBufferBindTexture", bind_texture},
    {"nvnCommandBufferBindTextures", bind_handle_array<OP_BIND_TEX, 0, false>},
    {"nvnCommandBufferBindTexturesDeferred", bind_handle_array<OP_BIND_TEX, 0, true>},
    {"nvnCommandBufferBindSeparateTexture", bind_single_handle<OP_BIND_TEX, NVN_SEPTEX_SLOT0>},
    {"nvnCommandBufferBindSeparateTextures", bind_handle_array<OP_BIND_TEX, NVN_SEPTEX_SLOT0, false>},
    {"nvnCommandBufferBindSeparateTexturesDeferred", bind_handle_array<OP_BIND_TEX, NVN_SEPTEX_SLOT0, true>},
    {"nvnCommandBufferBindSeparateSampler", bind_single_handle<OP_BIND_SAMP, 0>},
    {"nvnCommandBufferBindSeparateSamplers", bind_handle_array<OP_BIND_SAMP, 0, false>},
    {"nvnCommandBufferBindSeparateSamplersDeferred", bind_handle_array<OP_BIND_SAMP, 0, true>},
    {"nvnCommandBufferBindImage", bind_single_handle<OP_BIND_IMG, 0>},
    {"nvnCommandBufferBindImages", bind_handle_array<OP_BIND_IMG, 0, false>},
    {"nvnCommandBufferBindImagesDeferred", bind_handle_array<OP_BIND_IMG, 0, true>},
    {"nvnCommandBufferUpdateUniformBuffer", update_uniform_buffer},
    {"nvnCommandBufferDrawArrays", draw_arrays},
    {"nvnCommandBufferDrawArraysInstanced", draw_arrays_instanced},
    {"nvnCommandBufferDrawArraysIndirect", draw_arrays_indirect},
    {"nvnCommandBufferDrawElements", draw_elements},
    {"nvnCommandBufferDrawElementsBaseVertex", draw_elements_base_vertex},
    {"nvnCommandBufferDrawElementsInstanced", draw_elements_instanced},
    {"nvnCommandBufferDrawElementsIndirect", draw_elements_indirect},
    {"nvnCommandBufferMultiDrawArraysIndirectCount", multi_draw_arrays_indirect_count},
    {"nvnCommandBufferMultiDrawElementsIndirectCount", multi_draw_elements_indirect_count},
    {"nvnCommandBufferDispatchCompute", dispatch_compute},
    {"nvnCommandBufferDispatchComputeIndirect", dispatch_compute_indirect},
    {"nvnCommandBufferDrawTexture", draw_texture},
    {"nvnCommandBufferCopyBufferToBuffer", copy_buffer_to_buffer},
    {"nvnCommandBufferCopyBufferToTexture", copy_buffer_texture<OP_COPY_B2T, true>},
    {"nvnCommandBufferCopyTextureToBuffer", copy_buffer_texture<OP_COPY_T2B, false>},
    {"nvnCommandBufferCopyTextureToTexture", copy_texture_to_texture},
    {"nvnCommandBufferDownsample", downsample},
    {"nvnCommandBufferTiledDownsample", downsample},
    {"nvnCommandBufferClearBuffer", clear_buffer},
    {"nvnCommandBufferClearTexture", clear_texture<false>},
    {"nvnCommandBufferClearTexturei", clear_texture<true>},
    {"nvnCommandBufferClearTextureui", clear_texture<true>},
    {"nvnCommandBufferBarrier", barrier},
    {"nvnCommandBufferFenceSync", fence_sync},
    {"nvnCommandBufferWaitSync", wait_sync},
    {"nvnCommandBufferSignalEvent", signal_event},
    {"nvnCommandBufferWaitEvent", wait_event},
    {"nvnCommandBufferResetCounter", reset_counter},
    {"nvnCommandBufferReportCounter", report_counter},
    {"nvnCommandBufferReportValue", report_value},
    {"nvnCommandBufferBindTransformFeedbackBuffer", bind_tf_buffer},
    {"nvnCommandBufferBindTransformFeedbackBuffers", bind_tf_buffers},
    {"nvnCommandBufferBeginTransformFeedback", tf_state<0>},
    {"nvnCommandBufferEndTransformFeedback", tf_state<1>},
    {"nvnCommandBufferPauseTransformFeedback", tf_state<2>},
    {"nvnCommandBufferResumeTransformFeedback", tf_state<3>},
};
} // namespace

size_t nvn_linearize_command_handles(Ctx *context, uint64_t handles_addr, int32_t count,
                                     std::vector<uint8_t> &out_stream, size_t &out_ctl_bytes,
                                     std::vector<uint64_t> *fenced_syncs) {
    out_ctl_bytes = 0;
    size_t cmd_bytes = 0;
    if (out_stream.capacity() < 256 * 1024) out_stream.reserve(256 * 1024);
    visit_handles<true>(context, handles_addr, count, [&](uint64_t entry, std::span<const uint8_t> bytes) {
        if (fenced_syncs && ctl_len(entry) == CTL_ONE && bytes.size() == sizeof(op_hdr) + sizeof(uint64_t)) {
            op_hdr header;
            std::memcpy(&header, bytes.data(), sizeof header);
            if (header.op == OP_FENCE_SYNC) {
                uint64_t sync_addr;
                std::memcpy(&sync_addr, bytes.data() + sizeof header, sizeof sync_addr);
                fenced_syncs->push_back(sync_addr);
            }
        }
        const size_t pos = out_stream.size();
        out_stream.resize(pos + bytes.size());
        std::memcpy(out_stream.data() + pos, bytes.data(), bytes.size());
        cmd_bytes += bytes.size();
    }, &out_ctl_bytes);
    const op_hdr end_hdr{OP_END, sizeof(op_hdr)};
    const size_t pos = out_stream.size();
    out_stream.resize(pos + sizeof end_hdr);
    std::memcpy(out_stream.data() + pos, &end_hdr, sizeof end_hdr);
    return cmd_bytes;
}

GuestFn nvn_command_override(std::string_view name) {
    if (!name.starts_with("nvnCommandBuffer")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
