// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"

#include <cstring>
#include <iostream>
#include <stdexcept>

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
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
