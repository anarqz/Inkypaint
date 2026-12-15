// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>

int main() {
    try {
        pc_aot::GuestArena arena(1ull << 39);
        pc_aot::HorizonBoot horizon{arena};
        pc_aot::GuestRuntime runtime(arena.bytes(), pc_aot::HorizonBoot::service);
        Ctx context{};
        context.rt = &horizon;
        pc_aot::initialize_main_thread(arena, context);

        const uint64_t name = pc_aot::BootStackBase + 0x100;
        std::memcpy(arena.writable(name, 4).data(), "sm:", 4);
        context.x[1] = name;
        runtime.syscall(context, 0x1f);
        const auto manager = context.x[1];
        if (context.x[0] || !manager) throw std::runtime_error("Could not connect to sm:");

        const auto tls = context.tpidrro_el0;
        auto send = [&](uint64_t handle) {
            context.x[0] = handle;
            runtime.syscall(context, 0x21);
            if (context.x[0]) throw std::runtime_error("IPC transport failed");
        };

        // The title uses TIPC for SM, including the PID descriptor on registration.
        st<uint32_t>(tls, 16);
        st<uint32_t>(tls + 4, 0x80000000);
        st<uint32_t>(tls + 8, 1);
        send(manager);
        if (ld<uint32_t>(tls + 4) != 1 || ld<uint32_t>(tls + 8))
            throw std::runtime_error("TIPC registration result");

        const auto get_service = [&](const char (&service)[9]) {
            st<uint32_t>(tls, 17);
            st<uint32_t>(tls + 4, 2);
            std::memcpy(arena.writable(tls + 8, 8).data(), service, 8);
            send(manager);
        };
        get_service("set:sys\0");
        const auto settings = ld<uint32_t>(tls + 12);
        if (ld<uint32_t>(tls + 4) != 0x80000001 || ld<uint32_t>(tls + 8) != 32 ||
            !settings || ld<uint32_t>(tls + 16))
            throw std::runtime_error("TIPC service did not move a valid session handle");

        get_service("missing\0");
        if (ld<uint32_t>(tls + 4) != 1 || ld<uint32_t>(tls + 8) != 0xe15)
            throw std::runtime_error("Unserved TIPC services must fail lookup");

        const auto cmif = [&](uint64_t buffer, uint32_t type, uint32_t command) {
            st<uint32_t>(buffer, type);
            st<uint32_t>(buffer + 4, 8);
            st<uint32_t>(buffer + 16, 0x49434653);
            st<uint32_t>(buffer + 20, type == 6 ? 1 : 0);
            st<uint32_t>(buffer + 24, command);
            st<uint32_t>(buffer + 28, type == 6 ? 42 : 0);
        };
        cmif(tls, 6, 35);
        send(settings);
        if (ld<uint32_t>(tls + 16) != 0x4f434653 || ld<uint32_t>(tls + 24) ||
            ld<uint32_t>(tls + 28) != 42 || ld<float>(tls + 32) != 1.0f)
            throw std::runtime_error("CMIF vibration volume result");

        const uint64_t buffer = pc_aot::BootStackBase + 0x1000;
        cmif(buffer, 5, 3);
        context.x[0] = buffer;
        context.x[1] = 0x1000;
        context.x[2] = settings;
        runtime.syscall(context, 0x22);
        if (context.x[0] || ld<uint32_t>(buffer + 16) != 0x4f434653 ||
            ld<uint32_t>(buffer + 24) || ld<uint32_t>(buffer + 32))
            throw std::runtime_error("CMIF pointer buffer query through a user buffer");

        st<uint32_t>(tls + 4, 0x3ff); // Raw data would extend beyond the TLS buffer.
        context.x[0] = settings;
        runtime.syscall(context, 0x21);
        if (context.x[0] != 0xca01 || ld<uint32_t>(tls + 4) != 0x3ff)
            throw std::runtime_error("Malformed HIPC message was accepted or overwritten");

        context.x[0] = settings;
        runtime.syscall(context, 0x16);
        if (context.x[0]) throw std::runtime_error("Could not close IPC session");
        context.x[0] = settings;
        runtime.syscall(context, 0x21);
        if (context.x[0] != 0xe401) throw std::runtime_error("Closed IPC session remained usable");

        // Verify svcGetInfo codemod IDs and graceful InvalidEnum for unknown IDs.
        {
            auto get_info = [&](uint32_t id, uint64_t handle = 0xFFFF8001u, uint64_t sub = 0) {
                context.x[1] = id;
                context.x[2] = handle;
                context.x[3] = sub;
                runtime.syscall(context, 0x29);
                return std::pair<uint64_t, uint64_t>{context.x[0], context.x[1]};
            };
            if (auto [r, v] = get_info(9); r != 0 || !v)
                throw std::runtime_error("GetInfo(ResourceLimitHandle) failed");
            if (auto [r, v] = get_info(19); r != 0 || !v || arena.writable(v, 0x1000).empty())
                throw std::runtime_error("GetInfo(UserExceptionContextAddress) failed or not writable");
            if (auto [r, v] = get_info(24); r != 0 || v == 0)
                throw std::runtime_error("GetInfo(FreeThreadCount) failed");
            if (auto [r, v] = get_info(25); r != 0 || v == 0)
                throw std::runtime_error("GetInfo(TotalNonSystemMemorySize) failed");
            if (auto [r, v] = get_info(65000, 0); r != 0 || v != 0)
                throw std::runtime_error("GetInfo(IsEmummc) failed");
            if (auto [r, v] = get_info(9999); r != 0xf001)
                throw std::runtime_error("GetInfo(unknown) must return InvalidEnum (0xf001)");
        }

        // Verify svcBreak notification-only flag does not terminate.
        {
            context.x[0] = 0x80000000u;
            context.x[1] = 0;
            context.x[2] = 0;
            runtime.syscall(context, 0x26);
            if (context.x[0] != 0) throw std::runtime_error("Notification-only svcBreak failed");
        }

        // Verify svcMapPhysicalMemory / svcUnmapPhysicalMemory / svcQueryProcessMemory.
        {
            context.x[1] = 2; // AliasRegionAddress
            context.x[2] = 0xFFFF8001u;
            context.x[3] = 0;
            runtime.syscall(context, 0x29);
            if (context.x[0] != 0 || !context.x[1]) throw std::runtime_error("GetInfo(AliasRegionAddress) failed");
            const uint64_t paddr = context.x[1] + 0x200000;
            context.x[0] = paddr;
            context.x[1] = 0x10000;
            runtime.syscall(context, 0x2c);
            if (context.x[0] != 0) throw std::runtime_error("svcMapPhysicalMemory failed");

            const uint64_t mem_info = pc_aot::BootStackBase + 0x2000;
            context.x[0] = mem_info;
            context.x[1] = 0;
            context.x[2] = 0xFFFF8001u;
            context.x[3] = paddr;
            runtime.syscall(context, 0x76);
            if (context.x[0] != 0 || ld<uint32_t>(mem_info + 16) != 5u) // State::Normal
                throw std::runtime_error("svcQueryProcessMemory did not report Normal state");

            context.x[0] = paddr;
            context.x[1] = 0x10000;
            runtime.syscall(context, 0x2d);
            if (context.x[0] != 0) throw std::runtime_error("svcUnmapPhysicalMemory failed");
        }

        // Verify in-process svcCreateSession + svcSendSyncRequest + svcReplyAndReceive loopback (exlaunch IPC trick).
        {
            context.x[2] = 0;
            context.x[3] = 0;
            runtime.syscall(context, 0x40);
            if (context.x[0] != 0) throw std::runtime_error("svcCreateSession failed");
            const uint32_t server_h = static_cast<uint32_t>(context.x[1]);
            const uint32_t client_h = static_cast<uint32_t>(context.x[2]);
            if (!server_h || !client_h) throw std::runtime_error("svcCreateSession returned zero handle");

            const uint64_t server_tls = pc_aot::BootTlsBase + 0x2000;
            arena.commit(server_tls, 0x1000, pc_aot::GuestArena::State::ThreadLocal);
            const uint64_t handles_buf = pc_aot::BootStackBase + 0x2200;
            st<uint32_t>(handles_buf, server_h);

            std::string server_err;
            std::thread server_thread([&]() {
                try {
                    Ctx sctx{};
                    sctx.rt = &horizon;
                    sctx.tpidrro_el0 = server_tls;
                    // Receive request (reply_target = 0)
                    sctx.x[1] = handles_buf;
                    sctx.x[2] = 1;
                    sctx.x[3] = 0;
                    sctx.x[4] = ~uint64_t(0);
                    runtime.syscall(sctx, 0x43);
                    if (sctx.x[0] != 0 || sctx.x[1] != 0)
                        throw std::runtime_error("Server svcReplyAndReceive receive failed");
                    if (ld<uint32_t>(server_tls + 0) != 0x11223344u || ld<uint32_t>(server_tls + 4) != 0x55667788u)
                        throw std::runtime_error("Server did not receive client TLS payload");
                    // Reply with modified TLS and wait with timeout=0
                    st<uint32_t>(server_tls + 0, 0xaabbccddu);
                    st<uint32_t>(server_tls + 4, 0x99887766u);
                    sctx.x[1] = handles_buf;
                    sctx.x[2] = 0;
                    sctx.x[3] = server_h;
                    sctx.x[4] = 0;
                    runtime.syscall(sctx, 0x43);
                } catch (const std::exception &e) {
                    server_err = e.what();
                }
            });

            st<uint32_t>(tls + 0, 0x11223344u);
            st<uint32_t>(tls + 4, 0x55667788u);
            context.x[0] = client_h;
            runtime.syscall(context, 0x21);
            server_thread.join();
            if (!server_err.empty()) throw std::runtime_error(server_err);
            if (context.x[0] != 0 || ld<uint32_t>(tls + 0) != 0xaabbccddu || ld<uint32_t>(tls + 4) != 0x99887766u)
                throw std::runtime_error("Client did not receive loopback server reply");

            context.x[0] = client_h;
            runtime.syscall(context, 0x16);
            context.x[0] = server_h;
            runtime.syscall(context, 0x16);
        }

        // Verify svcCreateThread + svcGetThreadCoreMask + svcSetThreadCoreMask accept core 3 (codemod threads).
        {
            const uint64_t stack_base = pc_aot::BootStackBase + 0x200000;
            arena.commit(stack_base, 0x4000, pc_aot::GuestArena::State::Stack);
            context.x[1] = 0x1000; // non-zero 4-byte aligned entry (thread is not started)
            context.x[2] = 0;
            context.x[3] = stack_base + 0x4000;
            context.x[4] = 0x10; // priority
            context.x[5] = 3;    // core 3
            runtime.syscall(context, 0x08);
            if (context.x[0] != 0 || !context.x[1])
                throw std::runtime_error("svcCreateThread on core 3 failed");
            const uint32_t th = static_cast<uint32_t>(context.x[1]);
            context.x[2] = th;
            runtime.syscall(context, 0x0e);
            if (context.x[0] != 0 || context.x[1] != 3 || context.x[2] != 8)
                throw std::runtime_error("svcGetThreadCoreMask for core 3 mismatch");
            context.x[0] = th;
            context.x[1] = 3;
            context.x[2] = 0xF;
            runtime.syscall(context, 0x0f);
            if (context.x[0] != 0)
                throw std::runtime_error("svcSetThreadCoreMask with mask 0xF failed");
            context.x[0] = th;
            runtime.syscall(context, 0x16);
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
