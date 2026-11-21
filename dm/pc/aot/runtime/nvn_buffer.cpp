// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"
#include "nvn.h"

#include <atomic>
#include <cstddef>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr uint32_t BufferMagic = 0x00465542;
struct Builder { uint64_t device, pool, offset, size; };
struct Buffer {
    uint32_t magic, padding;
    uint64_t pool, reserved, offset, size;
};
static_assert(sizeof(Builder) <= sizeof(NVNbufferBuilder));
static_assert(sizeof(Buffer) <= sizeof(NVNbuffer));
static_assert(offsetof(Buffer, offset) == 0x18 && offsetof(Buffer, size) == 0x20);

void defaults(Ctx *context) {
    write_guest(context, context->x[0], Builder{read_guest<uint64_t>(context, context->x[0]), 0, 0, 0});
}

void set_device(Ctx *context) { write_guest(context, context->x[0], context->x[1]); }

void set_storage(Ctx *context) {
    const auto device = read_guest<uint64_t>(context, context->x[0]);
    write_guest(context, context->x[0], Builder{device, context->x[1], context->x[2], context->x[3]});
}

template<typename T, auto Field> void get_field(Ctx *context) {
    context->x[0] = read_guest<T>(context, context->x[0]).*Field;
}

void initialize(Ctx *context) {
    const auto builder = read_guest<Builder>(context, context->x[1]);
    if (!builder.pool) {
        context->x[0] = 0;
        return;
    }
    const auto pool = read_guest<Pool>(context, builder.pool);
    if (pool.magic != PoolMagic || !pool.storage ||
        (pool.flags & NVN_MEMORY_POOL_FLAGS_PHYSICAL) || builder.offset > pool.size) {
        context->x[0] = 0;
        return;
    }
    // The driver allows a buffer view to extend past its pool. Commands
    // must validate the range they actually read or write, as on the Mac.
    write_guest(context, context->x[0], Buffer{BufferMagic, 0, builder.pool, 0, builder.offset, builder.size});
    context->x[0] = 1;
}

void finalize(Ctx *context) { write_guest(context, context->x[0], uint32_t{0}); }

template<bool Cpu> void get_address(Ctx *context) {
    const auto buffer = read_guest<Buffer>(context, context->x[0]);
    if (buffer.magic != BufferMagic) throw std::runtime_error("Invalid NVN buffer");
    const auto pool = read_guest<Pool>(context, buffer.pool);
    if (pool.magic != PoolMagic || buffer.offset > pool.size)
        throw std::runtime_error("NVN buffer address is outside its pool");
    context->x[0] = Cpu && (pool.flags & (CpuNoAccess | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) ? 0 : pool.storage + buffer.offset;
}

template<bool BufferObject, std::memory_order Order> void cache_mapped_range(Ctx *context) {
    auto address = context->x[0], offset = context->x[1];
    const auto size = context->x[2];
    if constexpr (BufferObject) {
        const auto buffer = read_guest<Buffer>(context, address);
        if (buffer.magic != BufferMagic || offset > buffer.size || size > buffer.size - offset ||
            offset > UINT64_MAX - buffer.offset)
            throw std::runtime_error("NVN cache operation is outside its buffer");
        address = buffer.pool;
        offset += buffer.offset;
    }
    const auto pool = read_guest<Pool>(context, address);
    if (pool.magic != PoolMagic || offset > pool.size || size > pool.size - offset)
        throw std::runtime_error("NVN cache operation is outside its pool");
    // CPU-side records share the arena backing; notify the Vulkan backend so
    // persistent/staged GPU buffers synchronize dirty mapped ranges.
    std::atomic_thread_fence(Order);
    if (auto *backend = horizon(context).gpu_backend; backend && size) {
        if constexpr (Order == std::memory_order_release)
            backend->on_memory_pool_flush(pool.storage + offset, size);
        else
            backend->on_memory_pool_invalidate(pool.storage + offset, size);
    }
}

void debug_label(Ctx *) {}

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnBufferBuilderSetDefaults", defaults},
    {"nvnBufferBuilderSetDevice", set_device},
    {"nvnBufferBuilderSetStorage", set_storage},
    {"nvnBufferBuilderGetDevice", get_field<Builder, &Builder::device>},
    {"nvnBufferBuilderGetMemoryPool", get_field<Builder, &Builder::pool>},
    {"nvnBufferBuilderGetMemoryOffset", get_field<Builder, &Builder::offset>},
    {"nvnBufferBuilderGetSize", get_field<Builder, &Builder::size>},
    {"nvnBufferInitialize", initialize},
    {"nvnBufferFinalize", finalize},
    {"nvnBufferSetDebugLabel", debug_label},
    {"nvnBufferGetMemoryPool", get_field<Buffer, &Buffer::pool>},
    {"nvnBufferGetMemoryOffset", get_field<Buffer, &Buffer::offset>},
    {"nvnBufferGetSize", get_field<Buffer, &Buffer::size>},
    {"nvnBufferMap", get_address<true>},
    {"nvnBufferGetAddress", get_address<false>},
    {"nvnBufferFlushMappedRange", cache_mapped_range<true, std::memory_order_release>},
    {"nvnBufferInvalidateMappedRange", cache_mapped_range<true, std::memory_order_acquire>},
    {"nvnMemoryPoolFlushMappedRange", cache_mapped_range<false, std::memory_order_release>},
    {"nvnMemoryPoolInvalidateMappedRange", cache_mapped_range<false, std::memory_order_acquire>},
};
} // namespace

GuestFn nvn_buffer_override(std::string_view name) {
    if (!name.starts_with("nvnBuffer") && !name.starts_with("nvnMemoryPool")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
