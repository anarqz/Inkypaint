// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"

#include <exception>
#include <initializer_list>
#include <iostream>
#include <stdexcept>

int main(int argc, char **argv) {
    try {
        if (argc != 2) throw std::runtime_error("Expected a RomFS fixture image");
        pc_aot::GuestArena arena(1ull << 39);
        pc_aot::HorizonBoot horizon{arena};
        pc_aot::GuestRuntime runtime(arena.bytes(), pc_aot::HorizonBoot::service);
        horizon.romfs.set_image(argv[1]);
        Ctx context{};
        context.rt = &horizon;
        pc_aot::initialize_main_thread(arena, context);
        const auto call = [&](std::string_view name, std::initializer_list<uint64_t> arguments) {
            const auto fn = pc_aot::RomFsService::override_for(name);
            if (!fn) throw std::runtime_error("Missing RomFS override");
            std::copy(arguments.begin(), arguments.end(), context.x);
            fn(&context);
            return context.x[0];
        };
        const auto memory = pc_aot::BootStackBase;
        const auto path = memory + 0x20, handle_out = memory + 0x80;
        const auto count_out = memory + 0x90, buffer = memory + 0xa0;
        std::memcpy(hp(memory), "rom", 4);
        constexpr char name[] = "rom:/data\\./test";
        std::memcpy(hp(path), name, sizeof name);
        if (call("_ZN2nn2fs8MountRomEPKcPvm", {memory, 0, 0}))
            throw std::runtime_error("Could not mount fixture RomFS");
        if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", {handle_out, path, 1}))
            throw std::runtime_error("Could not open fixture entry");
        const uint64_t handle = ld<uint64_t>(handle_out);
        if (!handle || handle % 16) throw std::runtime_error("Invalid RomFS handle");
        if (call("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", {count_out, handle}) ||
            ld<uint64_t>(count_out) != 9)
            throw std::runtime_error("Incorrect fixture size");
        if (call("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", {count_out, handle, 4, buffer, 12}) ||
            ld<uint64_t>(count_out) != 5 || std::memcmp(hp(buffer), "paint", 5))
            throw std::runtime_error("Incorrect bounded read");
        if (!call("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", {handle, 4, buffer, 12}))
            throw std::runtime_error("ReadFileExact accepted a short read");
        if (!call("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", {handle, 0, 0, 4}))
            throw std::runtime_error("ReadFile accepted an unmapped destination");
        call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", {handle});
        if (call("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", {count_out, handle}) != 0xe401)
            throw std::runtime_error("Closed RomFS handle remained usable");
        std::cout << "Verified PC mount, path lookup, read and close\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
