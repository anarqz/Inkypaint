// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"
#include "nvn_boot.h"

#include <array>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

uint64_t g_base_fixture = 0;
extern const FnEntry fixture_table[];
extern const size_t fixture_table_size;

static void service(Ctx *ctx, uint32_t imm) {
    if (imm != 7 || ctx->x[0] != 42 || ctx->x[1] != 42)
        throw std::runtime_error("Unexpected guest SVC/register state");
    ctx->x[0] = 123;
}

static void verify_startup() {
    const auto crc = crc32_8(crc32_64(0xffffffffu, 0x3837363534333231ull), '9');
    const auto split = crc32_16(crc32_16(crc32_32(0xffffffffu, 0x34333231u), 0x3635u), 0x3837u);
    if (~crc != 0xcbf43926u || crc32_8(split, '9') != crc)
        throw std::runtime_error("Unexpected IEEE CRC32 runtime output");
    pc_aot::GuestArena arena(1ull << 39);
    pc_aot::HorizonBoot horizon{arena};
    pc_aot::GuestRuntime runtime(arena.bytes(), pc_aot::HorizonBoot::service);
    Ctx context{};
    context.rt = &horizon;
    pc_aot::initialize_main_thread(arena, context);
    pc_aot::startup_arguments(context, "nnosInitialize");
    if (context.sp != pc_aot::BootStackBase + pc_aot::BootStackSize ||
        arena.query(context.tpidrro_el0).state != pc_aot::GuestArena::State::ThreadLocal ||
        context.x[0] != pc_aot::BootThreadHandle || context.x[1])
        throw std::runtime_error("Invalid initial guest thread");
    context.x[1] = pc_aot::BootThreadHandle;
    runtime.syscall(context, 0x25);
    if (context.x[0] != 0 || context.x[1] != pc_aot::BootThreadId)
        throw std::runtime_error("Unexpected main thread ID");
    context.x[0] = pc_aot::BootThreadHandle;
    context.x[1] = 38;
    runtime.syscall(context, 0x0d);
    if (context.x[0]) throw std::runtime_error("Could not set boot thread priority");
    context.x[1] = pc_aot::BootThreadHandle;
    runtime.syscall(context, 0x0c);
    if (context.x[0] || context.x[1] != 38)
        throw std::runtime_error("Unexpected boot thread priority");
    context.x[0] = pc_aot::BootThreadHandle;
    context.x[1] = UINT32_MAX; // no ideal core requested
    context.x[2] = 4;
    runtime.syscall(context, 0x0f);
    if (context.x[0]) throw std::runtime_error("Could not set boot thread affinity");
    context.x[2] = pc_aot::BootThreadHandle;
    runtime.syscall(context, 0x0e);
    if (context.x[0] || context.x[1] != 2 || context.x[2] != 4)
        throw std::runtime_error("Unexpected boot thread affinity");
    context.x[1] = 0x400000;
    runtime.syscall(context, 0x01);
    const uint64_t heap = context.x[1];
    if (context.x[0] != 0 || arena.query(heap).size != 0x400000)
        throw std::runtime_error("Unexpected boot heap mapping");
    st<uint64_t>(heap + 0x200000, 17);
    context.x[1] = 0x200000;
    runtime.syscall(context, 0x01);
    if (context.x[0] != 0 || arena.query(heap).size != 0x200000)
        throw std::runtime_error("Could not shrink boot heap");
    context.x[1] = 0x400000;
    runtime.syscall(context, 0x01);
    if (context.x[0] != 0 || ld<uint64_t>(heap + 0x200000) != 0)
        throw std::runtime_error("Reopened boot heap should be zeroed");

    const auto page = pc_aot::BootStackBase + 0x4000;
    const auto output = pc_aot::BootStackBase + 0x8000;
    context.x[0] = page;
    context.x[1] = 0x4000;
    context.x[2] = 1;
    runtime.syscall(context, 0x02);
    if (context.x[0] || !arena.writable(page, 1).empty() || arena.writable(page - 1, 1).empty())
        throw std::runtime_error("Boot mapping did not protect the selected range");
    context.x[0] = page;
    context.x[2] = 0x10;
    context.x[3] = 0x10;
    runtime.syscall(context, 0x03);
    if (context.x[0]) throw std::runtime_error("Could not set the boot range attribute");
    context.x[0] = output;
    context.x[2] = page;
    runtime.syscall(context, 0x06);
    if (context.x[0] || ld<uint64_t>(output) != page || ld<uint64_t>(output + 8) != 0x4000 ||
        ld<uint32_t>(output + 0x14) != 0x10 || ld<uint32_t>(output + 0x18) != 1)
        throw std::runtime_error("QueryMemory did not report the protected range");

    context.x[1] = heap;
    context.x[2] = 0x1000;
    context.x[3] = 0;
    runtime.syscall(context, 0x15);
    const auto handle = static_cast<uint32_t>(context.x[1]);
    if (context.x[0] || !horizon.transfer_memory.contains(handle))
        throw std::runtime_error("Could not create transfer memory for guest heap");
    context.x[0] = handle;
    runtime.syscall(context, 0x16);
    if (context.x[0] || horizon.transfer_memory.contains(handle))
        throw std::runtime_error("Transfer memory handle was not closed");


    const auto vsync = horizon.create_vsync_event();
    if (!vsync) throw std::runtime_error("Could not allocate a VI vsync event");
    st<uint32_t>(output, vsync);
    auto poll_vsync = [&] {
        context.x[1] = output;
        context.x[2] = 1;
        context.x[3] = 0;
        runtime.syscall(context, 0x18);
    };
    horizon.vsync_events.at(vsync) = pc_aot::HorizonBoot::VsyncClock::now() + std::chrono::seconds(1);
    poll_vsync();
    if (context.x[0] != 0xea01) throw std::runtime_error("Vsync event signaled before its tick");
    horizon.vsync_events.at(vsync) = pc_aot::HorizonBoot::VsyncClock::now();
    poll_vsync();
    if (context.x[0] || context.x[1]) throw std::runtime_error("Vsync event did not signal on its tick");
    context.x[0] = vsync;
    runtime.syscall(context, 0x17);
    if (context.x[0]) throw std::runtime_error("Could not reset a signaled VI event");
    context.x[0] = vsync;
    runtime.syscall(context, 0x16);
    if (context.x[0]) throw std::runtime_error("Could not close a VI event");
    poll_vsync();
    if (context.x[0] != 0xe401) throw std::runtime_error("Closed VI event remained usable");

    pc_aot::install_nvn_entry_points(runtime);
    horizon.set_nvn_api("55.15");
    const auto builder = output + 0x100;
    const auto device = output + 0x200;
    const auto name = output + 0x300;
    auto bootstrap = [&](std::string_view entry) {
        auto bytes = arena.writable(name, entry.size() + 1);
        std::memcpy(bytes.data(), entry.data(), entry.size());
        bytes.back() = 0;
        context.x[0] = name;
        pc_aot::nvn_bootstrap(&context);
        if (!context.x[0]) throw std::runtime_error("NVN bootstrap returned a null address");
        return context.x[0];
    };
    const auto initialize = bootstrap("nvnDeviceInitialize");
    const auto get_proc = bootstrap("nvnDeviceGetProcAddress");
    const auto set_flags = bootstrap("nvnDeviceBuilderSetFlags");
    context.x[0] = builder;
    context.x[1] = 9;
    runtime.call(context, set_flags);
    context.x[0] = device;
    context.x[1] = builder;
    runtime.call(context, initialize);
    if (context.x[0] != 1 || ld<uint32_t>(device + 4) != 9)
        throw std::runtime_error("NVN device initialization did not copy builder flags");

    const auto get_integer = bootstrap("nvnDeviceGetInteger");
    context.x[0] = device;
    context.x[1] = name;
    runtime.call(context, get_proc);
    if (context.x[0] != get_integer) throw std::runtime_error("NVN lookup paths disagreed");
    context.x[0] = device;
    context.x[1] = 1;
    context.x[2] = output;
    runtime.call(context, get_integer);
    if (ld<uint32_t>(output) != 15) throw std::runtime_error("NVN minor version differs from the profile");

    const auto pool = output + 0x400;
    const auto descriptors = output + 0x500;
    const auto set_defaults = bootstrap("nvnMemoryPoolBuilderSetDefaults");
    const auto set_storage = bootstrap("nvnMemoryPoolBuilderSetStorage");
    const auto init_pool = bootstrap("nvnMemoryPoolInitialize");
    const auto pool_map = bootstrap("nvnMemoryPoolMap");
    const auto pool_address = bootstrap("nvnMemoryPoolGetBufferAddress");
    const auto init_samplers = bootstrap("nvnSamplerPoolInitialize");
    context.x[0] = builder;
    runtime.call(context, set_defaults);
    context.x[0] = builder;
    context.x[1] = heap;
    context.x[2] = 0x1000;
    runtime.call(context, set_storage);
    context.x[0] = pool;
    context.x[1] = builder;
    runtime.call(context, init_pool);
    if (context.x[0] != 1) throw std::runtime_error("Could not initialize a guest memory pool");
    context.x[0] = pool;
    runtime.call(context, pool_map);
    if (context.x[0]) throw std::runtime_error("GPU-only NVN pool was mapped by the CPU");
    context.x[0] = pool;
    runtime.call(context, pool_address);
    if (context.x[0] != heap) throw std::runtime_error("NVN pool lost its guest buffer address");
    context.x[0] = descriptors;
    context.x[1] = pool;
    context.x[2] = 0x800;
    context.x[3] = 0x41;
    runtime.call(context, init_samplers);
    if (context.x[0]) throw std::runtime_error("Sampler pool exceeded its backing allocation");
    context.x[0] = descriptors;
    context.x[3] = 0x40;
    runtime.call(context, init_samplers);
    if (context.x[0] != 1) throw std::runtime_error("Could not initialize a valid sampler pool");

    context.x[30] = 0xabc;
    try {
        runtime.call(context, 0x1234);
    } catch (const std::runtime_error &error) {
        if (std::string_view(error.what()).find("(0x1234) from LR 0xabc") != std::string_view::npos)
            return;
        throw;
    }
    throw std::runtime_error("Unavailable guest code was accepted");
}

int main(int argc, char **argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--startup") {
            verify_startup();
            return 0;
        }
        if (argc != 2) throw std::runtime_error("Expected the guest image path");
        std::ifstream input(argv[1], std::ios::binary);
        const std::vector<uint8_t> image{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        if (image.size() != 40) throw std::runtime_error("Unexpected guest image");

        alignas(16) std::array<uint8_t, 8192> guest{};
        pc_aot::GuestRuntime runtime(guest, service);
        constexpr uint64_t address = 0x1000;
        runtime.load(address, image, {fixture_table, fixture_table_size}, g_base_fixture);
        Ctx ctx{};
        ctx.x[2] = 16;
        ctx.x[3] = address + 28;
        runtime.call(ctx, address);
        if (g_base_fixture != address || ctx.x[0] != 123 || ctx.x[30] != address + 12 ||
            ld<uint64_t>(16) != 42 || !std::equal(image.begin(), image.end(), guest.data() + address))
            throw std::runtime_error("Lifted guest output did not match");
        runtime.call(ctx, address + 36);
        if (ctx.x[0] != 123 || ctx.x[30] != address + 12)
            throw std::runtime_error("Leaf return did not preserve guest registers");
        std::cout << "Verified AArch64 module loading, indirect calls, guest memory and SVC dispatch\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
