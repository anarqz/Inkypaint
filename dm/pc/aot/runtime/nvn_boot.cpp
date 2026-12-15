// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_boot.h"

#include "nvn_guest.h"
#include "ui_icons.h"
#include "nvn.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace pc_aot {
namespace {
// The last 64 KiB of the guest address space holds synthetic call targets.
// Lifted indirect calls dispatch through GuestRuntime without reading code
// bytes from these addresses or passing host pointers through guest memory.
constexpr std::string_view NvnNames[] = {
#include "pc_nvn_names.inc"
};
static_assert(std::size(NvnNames) < 0x10000 / 4);

constexpr int32_t DeviceInfo[] = {
#include "nvn_device_info.inc"
};
constexpr uint32_t DeviceMagic = 0x00564544;
using namespace nvn_guest;

void lookup_entry(Ctx *context, uint64_t address) {
    const auto input = horizon(context).arena.readable_prefix(address, 128);
    const auto end = std::ranges::find(input, uint8_t{0});
    if (end == input.end()) throw std::runtime_error("Invalid NVN entry point name");
    const std::string_view name(reinterpret_cast<const char *>(input.data()), end - input.begin());
    const auto slot = std::ranges::find(NvnNames, name);
    if (slot == std::end(NvnNames)) {
        std::fprintf(stderr, "[RED] PC NVN lookup of unknown name %.*s\n",
            static_cast<int>(name.size()), name.data());
        context->x[0] = 0;
        return;
    }
    context->x[0] = NvnEntryBase + 4 * (slot - std::begin(NvnNames));
}

void get_proc_address(Ctx *context) { lookup_entry(context, context->x[1]); }

void set_builder_defaults(Ctx *context) { write_guest(context, context->x[0], uint32_t{0}); }

void set_builder_flags(Ctx *context) { write_guest(context, context->x[0], uint32_t(context->x[1])); }

void get_builder_flags(Ctx *context) { context->x[0] = read_guest<uint32_t>(context, context->x[0]); }

void initialize_device(Ctx *context) {
    // NVN starts with a lower-left window origin and [-w,w] clip depth,
    // both encoded as zero. Device resources are allocated by later calls.
    const auto flags = read_guest<uint32_t>(context, context->x[1]);
    write_guest(context, context->x[0], Device{DeviceMagic, flags, 0, 0, 0, 0});
    context->x[0] = 1;
}

void finalize_device(Ctx *context) { write_guest(context, context->x[0], uint32_t{0}); }

void install_debug_callback(Ctx *context) {
    auto device = read_guest<Device>(context, context->x[0]);
    device.debug_callback = (context->x[3] & 0xff) ? context->x[1] : 0;
    device.debug_data = context->x[2];
    write_guest(context, context->x[0], device);
}

template<typename Object, auto Member> void set_member(Ctx *context) {
    auto object = read_guest<Object>(context, context->x[0]);
    using Value = std::remove_reference_t<decltype(object.*Member)>;
    object.*Member = static_cast<Value>(context->x[1]);
    write_guest(context, context->x[0], object);
}

void set_depth_mode(Ctx *context) {
    auto device = read_guest<Device>(context, context->x[0]);
    device.depth_mode = static_cast<uint32_t>(context->x[1]);
    write_guest(context, context->x[0], device);
    horizon(context).nvn_depth_mode.store(device.depth_mode, std::memory_order_relaxed);
}

template<typename Object, auto Member> void get_member(Ctx *context) {
    context->x[0] = read_guest<Object>(context, context->x[0]).*Member;
}

void get_device_integer(Ctx *context) {
    const auto item = static_cast<uint32_t>(context->x[1]);
    const auto &state = horizon(context);
    int32_t value = item < std::size(DeviceInfo) ? DeviceInfo[item] : 0;
    if (item == 0) value = static_cast<int32_t>(state.nvn_api_major);
    if (item == 1) value = static_cast<int32_t>(state.nvn_api_minor);
    if (item == 0x2e) value = 1; // Maxwell shader code major version
    if (item == 0x30) value = 16; // Maxwell shader code minor version
    write_guest(context, context->x[2], value);
}

// Keep the storage in the guest arena. The guest addresses can later be
// associated with VkBuffer ranges by the queue backend.
constexpr uint32_t GpuCached = 0x20;
constexpr uint32_t VirtualPool = NVN_MEMORY_POOL_FLAGS_VIRTUAL;
struct PoolBuilder {
    uint64_t device = 0, storage = 0, size = 0;
    uint32_t flags = CpuNoAccess | GpuCached;
    uint32_t padding = 0;
};
static_assert(sizeof(PoolBuilder) == 32);

void set_pool_defaults(Ctx *context) {
    // Only the device binding survives SetDefaults.
    const auto device = read_guest<uint64_t>(context, context->x[0]);
    write_guest(context, context->x[0], PoolBuilder{device});
}

void set_pool_storage(Ctx *context) {
    auto builder = read_guest<PoolBuilder>(context, context->x[0]);
    builder.storage = context->x[1];
    builder.size = context->x[2];
    write_guest(context, context->x[0], builder);
}

void initialize_pool(Ctx *context) {
    const auto address = context->x[0];
    const auto builder = read_guest<PoolBuilder>(context, context->x[1]);
    auto &state = horizon(context);
    auto storage = builder.storage;
    if (builder.flags & VirtualPool) {
        storage = state.virtual_memory.reserve(address, builder.size);
    } else if (storage && builder.size &&
               state.arena.readable_prefix(storage, builder.size).size() == builder.size) {
        state.virtual_memory.release(address);
    } else {
        storage = 0;
    }
    if (!storage) {
        context->x[0] = 0;
        return;
    }
    write_guest(context, address, Pool{PoolMagic, builder.flags, storage, builder.size});
    if (auto *backend = state.gpu_backend)
        backend->on_memory_pool_init(address, storage, builder.size, builder.flags);
    context->x[0] = 1;
}

void finalize_pool(Ctx *context) {
    auto &state = horizon(context);
    ui_icons_on_pool_finalize(context->x[0]);
    if (auto *backend = state.gpu_backend) backend->on_memory_pool_finalize(context->x[0]);
    state.virtual_memory.release(context->x[0]);
    write_guest(context, context->x[0], Pool{});
}

void map_pool(Ctx *context) {
    const auto pool = read_guest<Pool>(context, context->x[0]);
    context->x[0] = pool.flags & (CpuNoAccess | VirtualPool) ? 0 : pool.storage;
}

// NVNmappingRequest is opaque in the NVN header. This is the request layout
// used by nxnative's NVN memory pool implementation.
struct MappingRequest {
    uint64_t physical_pool;
    int64_t physical_offset, virtual_offset;
    uint64_t size;
    int32_t storage_class, padding;
};
static_assert(sizeof(MappingRequest) == 0x28);

void map_virtual(Ctx *context) {
    const auto destination = read_guest<Pool>(context, context->x[0]);
    const auto count = static_cast<int32_t>(context->x[1]);
    const auto address = context->x[2];
    context->x[0] = 0;
    if (destination.magic != PoolMagic || !(destination.flags & VirtualPool) || count < 0) return;
    auto &state = horizon(context);
    const auto bytes = size_t(count) * sizeof(MappingRequest);
    const auto input = state.arena.readable_prefix(address, bytes);
    if (input.size() != bytes) return;
    std::vector<NvnVirtualMemory::Mapping> requests;
    requests.reserve(count);
    for (int32_t index = 0; index < count; ++index) {
        MappingRequest request;
        std::memcpy(&request, input.data() + size_t(index) * sizeof request, sizeof request);
        uint64_t storage = 0;
        if (request.physical_pool) {
            const auto physical = read_guest<Pool>(context, request.physical_pool);
            const auto offset = static_cast<uint64_t>(request.physical_offset);
            if (physical.magic != PoolMagic || !physical.storage || (physical.flags & VirtualPool) ||
                offset % 4096 || offset > physical.size || request.size > physical.size - offset)
                return;
            storage = physical.storage + offset;
        }
        requests.push_back({uint64_t(request.virtual_offset), request.size, request.physical_pool, storage});
    }
    context->x[0] = state.virtual_memory.map(destination.storage, requests);
}

template<size_t DescriptorSize, bool Samplers = false> void initialize_descriptor_pool(Ctx *context) {
    const auto pool = read_guest<Pool>(context, context->x[1]);
    const auto offset = context->x[2];
    const auto count = static_cast<int32_t>(context->x[3]);
    if (pool.magic != PoolMagic || offset > pool.size || count < 0 ||
        uint64_t(count) > (pool.size - offset) / DescriptorSize) {
        context->x[0] = 0;
        return;
    }
    write_guest(context, context->x[0], DescriptorPool{context->x[1], offset, uint32_t(count), 0});
    auto &state = horizon(context);
    std::lock_guard lock(state.mutex);
    if constexpr (Samplers) {
        state.sampler_descriptors[context->x[0]].clear();
        state.dirty_sampler_slots.clear();
        ++state.sampler_pool_reset_gen;
        state.sampler_pool_dirty_gen = state.sampler_pool_gen.fetch_add(1, std::memory_order_release) + 1;
    } else {
        state.texture_descriptors[context->x[0]].clear();
        state.dirty_texture_slots.clear();
        ++state.texture_pool_reset_gen;
        state.texture_pool_dirty_gen = state.texture_pool_gen.fetch_add(1, std::memory_order_release) + 1;
    }
    context->x[0] = 1;
}

template<bool Samplers> void finalize_descriptor_pool(Ctx *context) {
    write_guest(context, context->x[0], DescriptorPool{});
    auto &state = horizon(context);
    std::lock_guard lock(state.mutex);
    if constexpr (Samplers) {
        state.sampler_descriptors.erase(context->x[0]);
        state.dirty_sampler_slots.clear();
        ++state.sampler_pool_reset_gen;
        state.sampler_pool_dirty_gen = state.sampler_pool_gen.fetch_add(1, std::memory_order_release) + 1;
    } else {
        state.texture_descriptors.erase(context->x[0]);
        state.dirty_texture_slots.clear();
        ++state.texture_pool_reset_gen;
        state.texture_pool_dirty_gen = state.texture_pool_gen.fetch_add(1, std::memory_order_release) + 1;
    }
}

void debug_label(Ctx *) {
    // Debug labels do not change pool storage or descriptor contents.
}

void finalize_command_handle(Ctx *) {
    // The game owns both storage blocks of a command handle.
}

void register_fast_clear(Ctx *context) {
    // Like nxnative, the portable host leaves fast-clear encoding to its
    // graphics driver and accepts the guest's optimization hint.
    context->x[0] = 1;
}

void texture_handle(Ctx *context) {
    context->x[0] = uint32_t(context->x[1]) | (uint64_t(uint32_t(context->x[2])) << 20);
}

template<unsigned Shift> void descriptor_handle(Ctx *context) {
    context->x[0] = uint64_t(uint32_t(context->x[1])) << Shift;
}

void get_current_timestamp_ns(Ctx *context) {
    static const auto epoch = std::chrono::steady_clock::now();
    context->x[0] = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - epoch).count());
}

void timestamp_to_ns(Ctx *context) {
    // NVNcounterData: u64 counter, u64 timestamp (already in nanosecond-scaled GPU ticks).
    const auto bytes = horizon(context).arena.readable_prefix(context->x[1], 16);
    uint64_t ts = 0;
    if (bytes.size() == 16) std::memcpy(&ts, bytes.data() + 8, 8);
    context->x[0] = ts;
}

void return_zero_entry(Ctx *context) { context->x[0] = 0; }

template<size_t Index> void unavailable(Ctx *) {
    throw std::runtime_error("[RED] Unimplemented PC NVN entry point " + std::string(NvnNames[Index]));
}

template<size_t Index> GuestFn entry_point() {
    constexpr auto name = NvnNames[Index];
    if (name == "nvnDeviceBuilderSetDefaults") return set_builder_defaults;
    if (name == "nvnDeviceBuilderSetFlags") return set_builder_flags;
    if (name == "nvnDeviceBuilderGetFlags") return get_builder_flags;
    if (name == "nvnDeviceInitialize") return initialize_device;
    if (name == "nvnDeviceFinalize") return finalize_device;
    if (name == "nvnDeviceGetProcAddress") return get_proc_address;
    if (name == "nvnDeviceGetInteger") return get_device_integer;
    if (name == "nvnDeviceFinalizeCommandHandle") return finalize_command_handle;
    if (name == "nvnDeviceSetDebugLabel" || name == "nvnMemoryPoolSetDebugLabel" ||
        name == "nvnTexturePoolSetDebugLabel" || name == "nvnSamplerPoolSetDebugLabel")
        return debug_label;
    if (name == "nvnDeviceInstallDebugCallback") return install_debug_callback;
    if (name == "nvnDeviceRegisterFastClearColor" || name == "nvnDeviceRegisterFastClearDepth" ||
        name == "nvnDeviceRegisterFastClearStencil" || name == "nvnDeviceRegisterFastClearColori" ||
        name == "nvnDeviceRegisterFastClearColorui")
        return register_fast_clear;
    if (name == "nvnDeviceGetCurrentTimestampInNanoseconds") return get_current_timestamp_ns;
    if (name == "nvnDeviceGetTimestampInNanoseconds") return timestamp_to_ns;
    if (name == "nvnDeviceApplyDeferredFinalizes" || name == "nvnDeviceSetIntermediateShaderCache" ||
        name == "nvnDeviceSetAutomaticCheckpointsByDebugGroup" ||
        name == "nvnDeviceSetAutomaticCheckpointsEnable" ||
        name == "nvnDeviceSetAutomaticCheckpointsMask" ||
        name == "nvnDeviceSetAutomaticCheckpointsSamplingInterval" ||
        name == "nvnDeviceSetCheckpointCallStacksEnable" ||
        name == "nvnDeviceSetCheckpointMaxCallStacksDepth" ||
        name == "nvnDeviceWalkDebugDatabase")
        return debug_label;
    if (name == "nvnBufferGetDebugID" || name == "nvnTextureGetDebugID" || name == "nvnSamplerGetDebugID" ||
        name == "nvnDeviceIsExternalDebuggerAttached" || name == "nvnDeviceGenerateDebugDomainId" ||
        name == "nvnSyncCreateGLSync" || name == "nvnSyncInitializeFromFencedGLSync")
        return return_zero_entry;
    if (name == "nvnDeviceGetTextureHandle") return texture_handle;
    if (name == "nvnDeviceGetImageHandle" || name == "nvnDeviceGetTexelFetchHandle" ||
        name == "nvnDeviceGetSeparateTextureHandle")
        return descriptor_handle<0>;
    if (name == "nvnDeviceGetSeparateSamplerHandle") return descriptor_handle<20>;
    if (name == "nvnDeviceSetWindowOriginMode") return set_member<Device, &Device::origin>;
    if (name == "nvnDeviceGetWindowOriginMode") return get_member<Device, &Device::origin>;
    if (name == "nvnDeviceSetDepthMode") return set_depth_mode;
    if (name == "nvnDeviceGetDepthMode") return get_member<Device, &Device::depth_mode>;
    if (name == "nvnMemoryPoolBuilderSetDefaults") return set_pool_defaults;
    if (name == "nvnMemoryPoolBuilderSetDevice") return set_member<PoolBuilder, &PoolBuilder::device>;
    if (name == "nvnMemoryPoolBuilderSetStorage") return set_pool_storage;
    if (name == "nvnMemoryPoolBuilderSetFlags") return set_member<PoolBuilder, &PoolBuilder::flags>;
    if (name == "nvnMemoryPoolBuilderGetDevice") return get_member<PoolBuilder, &PoolBuilder::device>;
    if (name == "nvnMemoryPoolBuilderGetMemory") return get_member<PoolBuilder, &PoolBuilder::storage>;
    if (name == "nvnMemoryPoolBuilderGetSize") return get_member<PoolBuilder, &PoolBuilder::size>;
    if (name == "nvnMemoryPoolBuilderGetFlags") return get_member<PoolBuilder, &PoolBuilder::flags>;
    if (name == "nvnMemoryPoolInitialize") return initialize_pool;
    if (name == "nvnMemoryPoolFinalize") return finalize_pool;
    if (name == "nvnMemoryPoolMap") return map_pool;
    if (name == "nvnMemoryPoolMapVirtual") return map_virtual;
    if (name == "nvnMemoryPoolGetBufferAddress") return get_member<Pool, &Pool::storage>;
    if (name == "nvnMemoryPoolGetSize") return get_member<Pool, &Pool::size>;
    if (name == "nvnMemoryPoolGetFlags") return get_member<Pool, &Pool::flags>;
    if (name == "nvnTexturePoolInitialize") return initialize_descriptor_pool<DeviceInfo[0x0f]>;
    if (name == "nvnSamplerPoolInitialize") return initialize_descriptor_pool<DeviceInfo[0x10], true>;
    if (name == "nvnTexturePoolFinalize") return finalize_descriptor_pool<false>;
    if (name == "nvnSamplerPoolFinalize") return finalize_descriptor_pool<true>;
    if (name == "nvnTexturePoolGetMemoryPool" || name == "nvnSamplerPoolGetMemoryPool")
        return get_member<DescriptorPool, &DescriptorPool::pool>;
    if (name == "nvnTexturePoolGetMemoryOffset" || name == "nvnSamplerPoolGetMemoryOffset")
        return get_member<DescriptorPool, &DescriptorPool::offset>;
    if (name == "nvnTexturePoolGetSize" || name == "nvnSamplerPoolGetSize")
        return get_member<DescriptorPool, &DescriptorPool::count>;
    if (const auto sampler = nvn_sampler_override(name)) return sampler;
    if (const auto queue = nvn_queue_override(name)) return queue;
    if (const auto texture = nvn_texture_override(name)) return texture;
    if (const auto window = nvn_window_override(name)) return window;
    if (const auto command = nvn_command_override(name)) return command;
    if (const auto pipeline = nvn_pipeline_override(name)) return pipeline;
    if (const auto vertex = nvn_vertex_override(name)) return vertex;
    if (const auto buffer = nvn_buffer_override(name)) return buffer;
    if (const auto program = nvn_program_override(name)) return program;
    if (const auto event = nvn_event_override(name)) return event;
    return unavailable<Index>;
}

template<size_t... Index> void register_entries(GuestRuntime &runtime, std::index_sequence<Index...>) {
    const GuestFn entries[] = {entry_point<Index>()...};
    for (size_t i = 0; i < sizeof...(Index); ++i) {
        runtime.register_override(NvnEntryBase + 4 * i, entries[i]);
    }
}
} // namespace

void install_nvn_entry_points(GuestRuntime &runtime) {
    register_entries(runtime, std::make_index_sequence<std::size(NvnNames)>{});
}

void nvn_bootstrap(Ctx *context) { lookup_entry(context, context->x[0]); }

const char *nvn_name_for_entry(uint64_t address) {
    if (address < NvnEntryBase) return nullptr;
    const size_t index = static_cast<size_t>((address - NvnEntryBase) / 4);
    if (index >= std::size(NvnNames)) return nullptr;
    // The table holds string literals, so the view's characters are NUL terminated.
    return NvnNames[index].data();
}

} // namespace pc_aot
