// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_program.h"

#include "nvn_guest.h"
#include "nvn.h"

#include <atomic>
#include <cstddef>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr uint32_t EventMagic = 0x544e5645; // 'EVNT'

struct EventBuilder {
    uint64_t pool;
    int64_t offset;
};
static_assert(sizeof(EventBuilder) <= sizeof(NVNeventBuilder));

struct Event {
    uint32_t magic;
    uint32_t reserved;
    uint64_t value_addr;
    uint64_t pool;
    int64_t offset;
};
static_assert(sizeof(Event) <= sizeof(NVNevent));

void builder_defaults(Ctx *context) {
    write_guest(context, context->x[0], EventBuilder{0, 0});
}

void builder_set_storage(Ctx *context) {
    write_guest(context, context->x[0], EventBuilder{context->x[1], static_cast<int64_t>(context->x[2])});
}

void builder_get_pool(Ctx *context) {
    context->x[0] = read_guest<EventBuilder>(context, context->x[0]).pool;
}

void builder_get_offset(Ctx *context) {
    context->x[0] = static_cast<uint64_t>(read_guest<EventBuilder>(context, context->x[0]).offset);
}

void builder_get_storage(Ctx *context) {
    const auto b = read_guest<EventBuilder>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], b.offset);
    context->x[0] = b.pool;
}

void initialize(Ctx *context) {
    const auto builder = read_guest<EventBuilder>(context, context->x[1]);
    if (!builder.pool || builder.offset < 0) {
        context->x[0] = 0;
        return;
    }
    const auto pool = read_guest<Pool>(context, builder.pool);
    const auto off = static_cast<uint64_t>(builder.offset);
    if (pool.magic != PoolMagic || !pool.storage || off > pool.size || pool.size - off < sizeof(uint32_t) ||
        (pool.storage + off) % alignof(uint32_t) != 0) {
        context->x[0] = 0;
        return;
    }
    write_guest(context, context->x[0], Event{EventMagic, 0, pool.storage + off, builder.pool, builder.offset});
    context->x[0] = 1;
}

void finalize(Ctx *context) {
    write_guest(context, context->x[0], Event{});
}

void get_value(Ctx *context) {
    const auto ev = read_guest<Event>(context, context->x[0]);
    if (ev.magic != EventMagic || !ev.value_addr) {
        context->x[0] = 0;
        return;
    }
    if (auto *backend = horizon(context).gpu_backend) backend->poll_host_events();
    const auto backing = horizon(context).virtual_memory.contiguous_backing(ev.value_addr, sizeof(uint32_t));
    if (!backing) {
        context->x[0] = 0;
        return;
    }
    const auto bytes = horizon(context).arena.writable(backing, sizeof(uint32_t));
    if (bytes.size() != sizeof(uint32_t)) {
        context->x[0] = 0;
        return;
    }
    const std::atomic_ref<uint32_t> value(*reinterpret_cast<uint32_t *>(bytes.data()));
    context->x[0] = value.load(std::memory_order_acquire);
}

void signal(Ctx *context) {
    const auto ev = read_guest<Event>(context, context->x[0]);
    if (ev.magic != EventMagic || !ev.value_addr) return;
    const auto mode = static_cast<uint32_t>(context->x[1]);
    const auto value = static_cast<uint32_t>(context->x[2]);
    const auto backing = horizon(context).virtual_memory.contiguous_backing(ev.value_addr, sizeof(uint32_t));
    if (!backing) return;
    auto bytes = horizon(context).arena.writable(backing, sizeof(uint32_t));
    if (bytes.size() != sizeof(uint32_t)) return;
    const std::atomic_ref<uint32_t> event(*reinterpret_cast<uint32_t *>(bytes.data()));
    if (mode == NVN_EVENT_SIGNAL_MODE_ADD) event.fetch_add(value, std::memory_order_release);
    else event.store(value, std::memory_order_release);
}

void get_pool(Ctx *context) {
    context->x[0] = read_guest<Event>(context, context->x[0]).pool;
}

void get_offset(Ctx *context) {
    context->x[0] = static_cast<uint64_t>(read_guest<Event>(context, context->x[0]).offset);
}

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnEventBuilderSetDefaults", builder_defaults},
    {"nvnEventBuilderSetStorage", builder_set_storage},
    {"nvnEventBuilderGetMemoryPool", builder_get_pool},
    {"nvnEventBuilderGetMemoryOffset", builder_get_offset},
    {"nvnEventBuilderGetStorage", builder_get_storage},
    {"nvnEventInitialize", initialize},
    {"nvnEventFinalize", finalize},
    {"nvnEventGetValue", get_value},
    {"nvnEventSignal", signal},
    {"nvnEventGetMemoryPool", get_pool},
    {"nvnEventGetMemoryOffset", get_offset},
};
} // namespace

GuestFn nvn_event_override(std::string_view name) {
    if (!name.starts_with("nvnEvent")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
