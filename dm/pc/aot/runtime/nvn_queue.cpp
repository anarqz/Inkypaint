// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"

#include "include/nvn.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <vector>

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

Queue load_queue(const Ctx *context, uint64_t address) {
    const auto queue = read_guest<Queue>(context, address);
    if (queue.magic != QueueMagic) throw std::runtime_error("Invalid NVN queue");
    return queue;
}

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
    write_guest(context, context->x[0], Queue{QueueMagic, origin, builder.device, 0, 0, 0, 0, 0});
    context->x[0] = 1;
}

void finalize(Ctx *context) {
    const auto queue = read_guest<Queue>(context, context->x[0]);
    if (queue.magic == QueueMagic) {
        if (auto *backend = horizon(context).gpu_backend) backend->finish_queue(context->x[0]);
    }
    write_guest(context, context->x[0], Queue{});
}

void get_error(Ctx *context) {
    if (context->x[1]) write_guest(context, context->x[1], NVNqueueErrorInfo{});
    context->x[0] = NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR;
}

void publish_sync(Ctx *context, uint64_t sync_addr, uint64_t fence) {
    auto sync = read_guest<Sync>(context, sync_addr);
    if (sync.magic != SyncMagic) throw std::runtime_error("Invalid NVN sync for FenceSync");
    sync.fenced = 1;
    sync.fence = fence;
    write_guest(context, sync_addr, sync);
}

void submit_commands(Ctx *context) {
    const auto queue_addr = context->x[0];
    auto queue = load_queue(context, queue_addr);
    const auto count = static_cast<int32_t>(context->x[1]);
    const auto handles_addr = context->x[2];
    if (count <= 0) return;

    // Thread-local scratch buffer avoids per-submission heap churn at 60 fps.
    thread_local std::vector<uint8_t> stream;
    thread_local std::vector<uint64_t> fenced_syncs;
    stream.clear();
    fenced_syncs.clear();
    size_t ctl_bytes = 0;
    const size_t cmd_bytes = nvn_linearize_command_handles(context, handles_addr, count, stream, ctl_bytes, &fenced_syncs);
    queue.total_cmd_bytes += cmd_bytes;
    queue.total_ctl_bytes += ctl_bytes;
    ++queue.submits;

    auto &host = horizon(context);
    if (auto *backend = host.gpu_backend) {
        queue.last_fence = backend->submit_owned_commands(queue_addr, queue.origin, stream);
    } else {
        queue.last_fence = host.next_fence_ticket.fetch_add(1, std::memory_order_relaxed);
    }
    // Publish on the calling thread. A guest wait can arrive before the async worker starts replay.
    // The submission fence also covers any staged readbacks and counters completed on the CPU.
    for (uint64_t sync_addr : fenced_syncs)
        publish_sync(context, sync_addr, queue.last_fence);
    if (!fenced_syncs.empty()) {
        static const bool trace = [] {
            const char *value = std::getenv("DM_PC_LOG_READBACK");
            return value && std::strtoull(value, nullptr, 10) != 0;
        }();
        static std::atomic<uint32_t> traced{0};
        if (trace && traced.fetch_add(1, std::memory_order_relaxed) < 16)
            std::fprintf(stderr, "[NVN] recorded fences ticket=%llu count=%zu\n",
                         static_cast<unsigned long long>(queue.last_fence), fenced_syncs.size());
    }
    write_guest(context, queue_addr, queue);
}

void flush(Ctx *context) {
    const auto queue_addr = context->x[0];
    (void)load_queue(context, queue_addr);
    if (auto *backend = horizon(context).gpu_backend) backend->flush_queue(queue_addr);
}

void finish(Ctx *context) {
    const auto queue_addr = context->x[0];
    (void)load_queue(context, queue_addr);
    if (auto *backend = horizon(context).gpu_backend) backend->finish_queue(queue_addr);
}

void fence_sync(Ctx *context) {
    const auto queue = load_queue(context, context->x[0]);
    publish_sync(context, context->x[1], queue.last_fence);
}

void queue_wait_sync(Ctx *context) {
    const auto queue_addr = context->x[0];
    (void)load_queue(context, queue_addr);
    const auto sync = read_guest<Sync>(context, context->x[1]);
    if (sync.magic != SyncMagic) {
        context->x[0] = 0;
        return;
    }
    // nvnQueueWaitSync is a GPU-side queue wait, not a CPU stall.
    // All NVN queues submit in FIFO order to the single Vulkan graphics queue,
    // so prior GPU work fenced by sync.fence already completes in order without blocking the CPU.
    context->x[0] = 1;
}

void present_texture(Ctx *context) {
    const auto queue_addr = context->x[0];
    (void)load_queue(context, queue_addr);
    nvn_window_present(context, queue_addr, context->x[1], static_cast<int32_t>(context->x[2]));
}

template<auto Member> void get_queue_usage(Ctx *context) {
    context->x[0] = load_queue(context, context->x[0]).*Member;
}

void reset_memory_usage(Ctx *context) {
    auto queue = load_queue(context, context->x[0]);
    queue.total_cmd_bytes = 0;
    queue.total_ctl_bytes = 0;
    queue.total_compute_bytes = 0;
    write_guest(context, context->x[0], queue);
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
    const auto timeout_ns = context->x[1];
    if (sync.magic != SyncMagic) {
        context->x[0] = NVN_SYNC_WAIT_RESULT_FAILED;
        return;
    }
    if (!sync.fenced || !sync.fence) {
        context->x[0] = NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
        return;
    }
    if (auto *backend = horizon(context).gpu_backend) {
        context->x[0] = backend->wait_fence(sync.fence, timeout_ns);
    } else {
        context->x[0] = NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
    }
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
    {"nvnQueueSubmitCommands", submit_commands},
    {"nvnQueueFlush", flush},
    {"nvnQueueFinish", finish},
    {"nvnQueueFenceSync", fence_sync},
    {"nvnQueueWaitSync", queue_wait_sync},
    {"nvnQueuePresentTexture", present_texture},
    {"nvnQueueGetTotalCommandMemoryUsed", get_queue_usage<&Queue::total_cmd_bytes>},
    {"nvnQueueGetTotalControlMemoryUsed", get_queue_usage<&Queue::total_ctl_bytes>},
    {"nvnQueueGetTotalComputeMemoryUsed", get_queue_usage<&Queue::total_compute_bytes>},
    {"nvnQueueResetMemoryUsageCounts", reset_memory_usage},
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
