// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"

#include "include/nvn.h"

#include <array>

namespace pc_aot {
namespace {
using namespace nvn_guest;

enum : size_t { CommandMemory, ComputeMemory, ControlMemory };
constexpr std::array<uint32_t, 3> DefaultSize{65536, 262144, 16384};
struct QueueBuilder {
    uint64_t device, memory, memory_size;
    uint32_t flags, priority, flush_threshold;
    std::array<uint32_t, 3> sizes;
    uint8_t set_sizes;
};

void defaults(Ctx *context) {
    QueueBuilder builder{};
    builder.device = read_guest<uint64_t>(context, context->x[0]);
    write_guest(context, context->x[0], builder);
}

template<auto Member> void set_value(Ctx *context) {
    auto builder = read_guest<QueueBuilder>(context, context->x[0]);
    using Value = std::remove_reference_t<decltype(builder.*Member)>;
    builder.*Member = static_cast<Value>(context->x[1]);
    write_guest(context, context->x[0], builder);
}

template<auto Member> void get_value(Ctx *context) {
    context->x[0] = read_guest<QueueBuilder>(context, context->x[0]).*Member;
}

template<size_t Kind> void set_memory_size(Ctx *context) {
    auto builder = read_guest<QueueBuilder>(context, context->x[0]);
    builder.sizes[Kind] = static_cast<uint32_t>(context->x[1]);
    builder.set_sizes |= 1u << Kind;
    write_guest(context, context->x[0], builder);
}

template<size_t Kind> void get_memory_size(Ctx *context) {
    const auto builder = read_guest<QueueBuilder>(context, context->x[0]);
    write_guest(context, context->x[1], builder.sizes[Kind]);
    context->x[0] = (builder.set_sizes >> Kind) & 1;
}

uint64_t queue_memory_size(const QueueBuilder &builder) {
    uint64_t size = 0;
    for (size_t index = 0; index < DefaultSize.size(); ++index)
        size += builder.set_sizes & (1u << index) ? builder.sizes[index] : DefaultSize[index];
    return (size + 4095) & ~uint64_t(4095);
}

void get_queue_memory_size(Ctx *context) {
    context->x[0] = queue_memory_size(read_guest<QueueBuilder>(context, context->x[0]));
}

void set_queue_memory(Ctx *context) {
    auto builder = read_guest<QueueBuilder>(context, context->x[0]);
    builder.memory = context->x[1];
    builder.memory_size = context->x[2];
    write_guest(context, context->x[0], builder);
}

void initialize(Ctx *context) {
    const auto builder = read_guest<QueueBuilder>(context, context->x[1]);
    if (builder.memory && (builder.memory_size < queue_memory_size(builder) ||
        horizon(context).arena.writable(builder.memory, builder.memory_size).empty())) {
        context->x[0] = 0;
        return;
    }
    const auto origin = builder.device ?
        read_guest<Device>(context, builder.device).origin : uint32_t(NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT);
    write_guest(context, context->x[0], Queue{QueueMagic, origin, builder.device});
    context->x[0] = 1;
}

void finalize(Ctx *context) { write_guest(context, context->x[0], Queue{}); }

void get_error(Ctx *context) {
    if (context->x[1]) write_guest(context, context->x[1], NVNqueueErrorInfo{});
    context->x[0] = NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR;
}

void debug_label(Ctx *) {
    // Matches nxnative's label handling for queues.
}

void initialize_sync(Ctx *context) {
    write_guest(context, context->x[0], Sync{SyncMagic, 0, 0});
    context->x[0] = 1;
}

void finalize_sync(Ctx *context) { write_guest(context, context->x[0], Sync{}); }

void wait_sync(Ctx *context) {
    const auto sync = read_guest<Sync>(context, context->x[0]);
    if (sync.magic != SyncMagic) context->x[0] = NVN_SYNC_WAIT_RESULT_FAILED;
    else if (!sync.fenced) context->x[0] = NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
    else throw std::runtime_error("[RED] PC NVN submitted sync requires a Vulkan queue");
}

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnQueueBuilderSetDefaults", defaults},
    {"nvnQueueBuilderSetDevice", set_value<&QueueBuilder::device>},
    {"nvnQueueBuilderSetFlags", set_value<&QueueBuilder::flags>},
    {"nvnQueueBuilderSetQueuePriority", set_value<&QueueBuilder::priority>},
    {"nvnQueueBuilderGetQueuePriority", get_value<&QueueBuilder::priority>},
    {"nvnQueueBuilderSetCommandFlushThreshold", set_value<&QueueBuilder::flush_threshold>},
    {"nvnQueueBuilderGetCommandFlushThreshold", get_value<&QueueBuilder::flush_threshold>},
    {"nvnQueueBuilderGetDevice", get_value<&QueueBuilder::device>},
    {"nvnQueueBuilderGetFlags", get_value<&QueueBuilder::flags>},
    {"nvnQueueBuilderSetCommandMemorySize", set_memory_size<CommandMemory>},
    {"nvnQueueBuilderSetComputeMemorySize", set_memory_size<ComputeMemory>},
    {"nvnQueueBuilderSetControlMemorySize", set_memory_size<ControlMemory>},
    {"nvnQueueBuilderGetCommandMemorySize", get_memory_size<CommandMemory>},
    {"nvnQueueBuilderGetComputeMemorySize", get_memory_size<ComputeMemory>},
    {"nvnQueueBuilderGetControlMemorySize", get_memory_size<ControlMemory>},
    {"nvnQueueBuilderGetQueueMemorySize", get_queue_memory_size},
    {"nvnQueueBuilderSetQueueMemory", set_queue_memory},
    {"nvnQueueBuilderGetMemorySize", get_value<&QueueBuilder::memory_size>},
    {"nvnQueueBuilderGetMemory", get_value<&QueueBuilder::memory>},
    {"nvnQueueInitialize", initialize},
    {"nvnQueueFinalize", finalize},
    {"nvnQueueGetError", get_error},
    {"nvnQueueSetDebugLabel", debug_label},
    {"nvnSyncInitialize", initialize_sync},
    {"nvnSyncFinalize", finalize_sync},
    {"nvnSyncWait", wait_sync},
    {"nvnSyncSetDebugLabel", debug_label},
};
} // namespace

GuestFn nvn_queue_override(std::string_view name) {
    if (!name.starts_with("nvnQueue") && !name.starts_with("nvnSync")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
